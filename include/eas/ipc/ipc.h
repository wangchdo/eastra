/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RPMsg static-vrings link over an IPC doorbell mailbox
 *
 * Host side of an OpenAMP-style RPMsg link towards a peer
 * processor, wire-compatible with Zephyr's ipc_rpmsg_static_vrings
 * backend (and its hci_ipc sample) over the generic IPC mailbox
 * driver: bulk data lives in a shared-memory window both sides
 * reserve, kicks go through mailbox_signal()/mailbox_subscribe().
 *
 * One @c struct rpmsg_link is one physical link.  Endpoints
 * (@c struct rpmsg_ept) multiplex it: the peer announces endpoint
 * names through the RPMsg name service, an endpoint opened with a
 * matching name binds to that announcement and then exchanges
 * messages with it.  All fields but the endpoint's name/recv/
 * user_data are internal state; declare instances as static
 * storage and drive them through the functions below.
 *
 * Bring-up contract: rpmsg_link_init() clears and republishes the
 * shared memory, then releases the peer from reset through
 * mailbox_release_peer() and publishes the virtio DRIVER_OK status
 * last.  Callers only choose when that happens (after the memory
 * window is safe to hand out) -- the warm-reset ordering hazard
 * (a stale DRIVER_OK letting the peer come up on last session's
 * vrings) is handled inside.
 */

#ifndef EAS_IPC_IPC_H
#define EAS_IPC_IPC_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>
#include <eas/mutex.h>
#include <eas/semaphore.h>
#include <eas/thread.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Local bound on descriptors per vring: sizes the fixed cookie
 * and free-stack arrays in struct rpmsg_vq.  Not a wire
 * constant -- the actual descriptor count is derived from the
 * shared-memory geometry at rpmsg_link_init() time and must stay
 * within this cap. */
#define RPMSG_MAX_DESC 64u

/** Name-service endpoint address (wire constant). */
#define RPMSG_NS_EPT_ADDR 0x35u

/* ---- virtio wire structures (open-amp layouts, packed) --------------- */

#define VR_DESC_F_WRITE     2u
#define VR_USED_F_NO_NOTIFY 1u

#define VIRTIO_CONFIG_STATUS_DRIVER_OK 0x04u

struct vr_desc {
	uint64_t addr;
	uint32_t len;
	uint16_t flags;
	uint16_t next;
} __attribute__((packed));

struct vr_avail {
	uint16_t flags;
	uint16_t idx;
	uint16_t ring[];
} __attribute__((packed));

struct vr_used_elem {
	uint32_t id;
	uint32_t len;
} __attribute__((packed));

struct vr_used {
	uint16_t flags;
	uint16_t idx;
	struct vr_used_elem ring[];
} __attribute__((packed));

/** RPMsg message header (payload follows in the same buffer). */
struct rpmsg_hdr {
	uint32_t src;
	uint32_t dst;
	uint32_t reserved;
	uint16_t len;
	uint16_t flags;
} __attribute__((packed));

/** Name-service announcement payload. */
struct rpmsg_ns_msg {
	char name[32];
	uint32_t addr;
	uint32_t flags;
} __attribute__((packed));

#define RPMSG_NS_CREATE  0u
#define RPMSG_NS_DESTROY 1u

/** One virtqueue (internal state of a link). */
struct rpmsg_vq {
	volatile struct vr_desc *desc;
	volatile struct vr_avail *avail;
	volatile struct vr_used *used;
	unsigned int num;
	uint16_t used_cons;                  /* next used slot to consume */
	uint16_t desc_stack[RPMSG_MAX_DESC]; /* free descriptor stack */
	uint32_t desc_sp;
	void *cookies[RPMSG_MAX_DESC]; /* desc index -> buffer */
};

/** One link towards one peer processor (internal state). */
struct rpmsg_link {
	const struct device *ipc;
	unsigned int tx_channel;
	unsigned int rx_channel;
	uintptr_t shm_base;
	size_t shm_size;
	unsigned int buf_size;
	unsigned int num_desc;

	uintptr_t pool_base;
	struct rpmsg_vq rx;
	struct rpmsg_vq tx;

	void *tx_free[RPMSG_MAX_DESC];
	uint32_t tx_free_cnt;

	/* serializes the TX buffer path (senders and the RX
	 * thread's NS bind ack) */
	struct eas_mutex tx_lock;
	struct eas_sem rx_sem;

	struct eas_thread rx_thread;

	struct rpmsg_ept *epts; /* registered endpoints */
	uint16_t next_local_addr;
};

/**
 * Endpoint receive callback.
 *
 * Invoked on the link's RX thread with one complete message; @p
 * data points into a shared-memory buffer valid only until the
 * callback returns (copy what you keep).
 */
typedef void (*rpmsg_recv_cb)(struct rpmsg_ept *ept, const void *data, uint16_t len);

/** One named endpoint on a link (link/addr state is internal). */
struct rpmsg_ept {
	/* internal */
	struct rpmsg_ept *next;
	struct rpmsg_link *link;
	uint16_t local_addr;
	uint32_t remote_addr;
	volatile bool bound;

	/* set at rpmsg_ept_open() */
	const char *name; /**< NS name this endpoint binds to. */
	rpmsg_recv_cb recv;
	void *user_data;
};

/** Link configuration, consumed once by rpmsg_link_init(). */
struct rpmsg_link_cfg {
	const struct device *ipc; /**< Doorbell mailbox towards the peer. */
	unsigned int tx_channel;  /**< Doorbell channel, this -> peer. */
	unsigned int rx_channel;  /**< Doorbell channel, peer -> this. */
	uintptr_t shm_base;       /**< Shared-memory window start. */
	size_t shm_size;          /**< Shared-memory window size. */
	/** One RPMsg buffer (payload plus the 16-byte header); a link
	 *  parameter BOTH sides must agree on -- the buffer-pool and
	 *  vring layout formulas depend on it.  512 is the
	 *  open-amp/Zephyr default. */
	unsigned int buf_size;
	void *rx_stack; /**< Caller-provided RX thread stack. */
	size_t rx_stack_size;
	unsigned int rx_priority; /**< RX thread priority. */
};

/**
 * Bring a link up: zero and republish the shared memory (status
 * word, vrings, buffer pools), arm the doorbell subscription,
 * start the RX thread, then release the peer through
 * mailbox_release_peer() and publish DRIVER_OK last.
 *
 * @return 0 on success, -EINVAL on unsuitable shared-memory
 *         geometry.
 */
int rpmsg_link_init(struct rpmsg_link *link, const struct rpmsg_link_cfg *cfg);

/**
 * Register @p ept on @p link, binding to the name-service
 * announcement @p name.  The endpoint becomes usable once the
 * peer announces it (rpmsg_ept_send() waits for that, bounded).
 */
int rpmsg_ept_open(struct rpmsg_ept *ept, struct rpmsg_link *link, const char *name,
		   rpmsg_recv_cb recv, void *user_data);

/**
 * Send one message to the endpoint's peer.  Waits a bounded time
 * for the name-service handshake, then retries through short link
 * congestion.
 *
 * @return 0 on success, -ENOTCONN when the peer has not bound the
 * endpoint by then (nothing is queued), -ENOMEM when the link stays
 * congested.
 */
int rpmsg_ept_send(struct rpmsg_ept *ept, const void *buf, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* EAS_IPC_IPC_H */
