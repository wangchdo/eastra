/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/*
 * RPMsg static-vrings link, host side.
 *
 * Wire protocol facts implemented here, mirroring Zephyr's
 * ipc_rpmsg_static_vrings backend and open-amp's rpmsg_virtio (the
 * peer runs a stock Zephyr image, e.g. the hci_ipc sample):
 *
 * Shared memory (a window the linker keeps out of the kernel's
 * hands), laid out by a formula both sides compute independently:
 *
 *   shm + 0                STATUS  (u8: host writes DRIVER_OK last)
 *   ROUND_UP(shm + 4, 4)   buffer pool, 2 * num_desc * buf_size:
 *                            first half posted as RX buffers for the
 *                            peer to fill, second half used for TX
 *   pool + 2*num*bufs      RX VRING (host receives)
 *   ROUND_UP(rx_vq + ...)  TX VRING (host transmits)
 *
 * Vrings follow the virtio layout (descriptor table, avail ring,
 * used ring).  The host zeroes them at init, is the only avail-ring
 * writer on both, and consumes the used rings; the peer does the
 * inverse.  Kicks are bare IPC doorbells: host -> peer on the TX
 * channel for every avail update, peer -> host on the RX channel
 * whenever it fills buffers.
 *
 * Endpoint discovery is the RPMsg name service: the peer announces
 * endpoint names to address 0x35; a matching rpmsg_ept_open()
 * binding answers with a zero-length message (the peer treats that
 * as "bound").  Every other message in both directions is one
 * complete datagram to the endpoint's address.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/device.h>
#include <eas/drivers/mailbox.h>
#include <eas/mutex.h>
#include <eas/semaphore.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <sys_io.h>

#include <eas/ipc/ipc.h>
#include <eas/log.h>

EAS_LOG_REGISTER(ipc, CONFIG_IPC_LOG_LEVEL);

/* ---- link geometry (both sides must agree) ------------------------- */

#define VRING_ALIGN 4u
#define STATUS_SIZE VRING_ALIGN
#define VRING_COUNT 2u

/* First local endpoint address handed out (anything but the NS
 * address works; the peer replies to whatever src it observed). */
#define RPMSG_LOCAL_ADDR_FIRST 0x40u

/* Bounded wait for the name-service handshake before sending. */
#define RPMSG_BIND_TIMEOUT_MS 2000u

static inline size_t vr_align_up(size_t v)
{
	return (v + VRING_ALIGN - 1u) & ~(size_t)(VRING_ALIGN - 1);
}

/** open-amp vring_size(): descriptor table + avail (padded) + used. */
static size_t vr_vring_size(unsigned int num)
{
	size_t sz = num * sizeof(struct vr_desc) + 4u + 2u * num + 2u;

	sz = vr_align_up(sz);
	return sz + 4u + num * sizeof(struct vr_used_elem) + 2u;
}

/** Zephyr optimal_num_desc(): largest power-of-two desc count that fits. */
static unsigned int vr_optimal_num_desc(size_t shm_size, unsigned int buf_size)
{
	size_t avail = shm_size - STATUS_SIZE;
	unsigned int num = 1;

	while (avail > VRING_COUNT * (vr_align_up((size_t)buf_size * num) +
				      vr_align_up(vr_vring_size(num))))
		num++;
	num--;

	return num <= 1u ? 0u : 1u << (31u - __builtin_clz(num));
}

static inline void vr_barrier(void)
{
	__asm__ volatile("dmb" ::: "memory");
}

static void vr_vq_init(struct rpmsg_vq *vq, uintptr_t addr, unsigned int num)
{
	vq->desc = (volatile struct vr_desc *)addr;
	vq->avail = (volatile struct vr_avail *)(addr + num * sizeof(struct vr_desc));
	vq->used = (volatile struct vr_used *)vr_align_up(addr + num * sizeof(struct vr_desc) + 4u +
							  2u * num + 2u);
	vq->num = num;
	vq->used_cons = 0;
	vq->desc_sp = 0;
	for (unsigned int i = 0; i < num; i++) {
		vq->desc_stack[i] = (uint16_t)i;
		vq->cookies[i] = NULL;
	}
	vq->desc_sp = num;
}

static uint16_t vr_desc_alloc(struct rpmsg_vq *vq)
{
	if (vq->desc_sp == 0)
		return 0xFFFF;
	return vq->desc_stack[--vq->desc_sp];
}

static void vr_desc_free(struct rpmsg_vq *vq, uint16_t idx)
{
	vq->cookies[idx] = NULL;
	vq->desc_stack[vq->desc_sp++] = idx;
}

/** Point @p desc_idx at @p buf and publish it on the avail ring. */
static void vr_avail_publish(struct rpmsg_vq *vq, uint16_t desc_idx, void *buf, uint32_t len,
			     bool writable)
{
	volatile struct vr_desc *d = &vq->desc[desc_idx];

	d->addr = (uint64_t)(uintptr_t)buf;
	d->len = len;
	d->flags = writable ? VR_DESC_F_WRITE : 0;
	d->next = 0;
	vr_barrier();

	uint16_t slot = vq->avail->idx & (uint16_t)(vq->num - 1u);

	vq->avail->ring[slot] = desc_idx;
	vr_barrier();
	vq->avail->idx++;
}

/* ---- TX path (this -> peer) ----------------------------------------- */

/** Recycle buffers the peer returned through the TX vring used ring. */
static void tx_drain_used(struct rpmsg_link *l)
{
	while (l->tx.used->idx != l->tx.used_cons) {
		vr_barrier();

		uint16_t slot = l->tx.used_cons & (uint16_t)(l->tx.num - 1u);
		uint16_t desc_idx = (uint16_t)l->tx.used->ring[slot].id;

		l->tx.used_cons++;

		if (l->tx.cookies[desc_idx] != NULL && l->tx_free_cnt < l->num_desc)
			l->tx_free[l->tx_free_cnt++] = l->tx.cookies[desc_idx];
		vr_desc_free(&l->tx, desc_idx);
	}
}

/**
 * Acquire a TX buffer (recycling first, the free list second) and a
 * descriptor for it.  Returns the RPMsg header to fill, or NULL
 * when the link is congested.  Caller holds tx_lock.
 */
static struct rpmsg_hdr *tx_acquire(struct rpmsg_link *l, uint16_t *desc_idx)
{
	struct rpmsg_hdr *hdr;

	tx_drain_used(l);

	if (l->tx_free_cnt == 0)
		return NULL;
	hdr = l->tx_free[--l->tx_free_cnt];

	*desc_idx = vr_desc_alloc(&l->tx);
	if (*desc_idx == 0xFFFF) {
		l->tx_free[l->tx_free_cnt++] = hdr;
		return NULL;
	}

	return hdr;
}

/** Publish a filled buffer and kick the peer.  Caller holds tx_lock. */
static void tx_commit(struct rpmsg_link *l, struct rpmsg_hdr *hdr, uint16_t desc_idx)
{
	vr_avail_publish(&l->tx, desc_idx, hdr, l->buf_size, false);
	l->tx.cookies[desc_idx] = hdr;

	if (!(l->tx.used->flags & VR_USED_F_NO_NOTIFY))
		mailbox_signal(l->ipc, l->tx_channel);
}

/**
 * Send @p len bytes of @p payload from @p src to @p dst, or a
 * zero-length message when @p payload is NULL.  Bounded-retries
 * through short link congestion.
 */
static int tx_frame(struct rpmsg_link *l, uint32_t src, uint32_t dst, const void *payload,
		    uint16_t len)
{
	struct rpmsg_hdr *hdr;
	uint16_t desc_idx;
	int rc = -ENOMEM;

	if (eas_mutex_lock(&l->tx_lock, EAS_MUTEX_WAIT_FOREVER) != 0)
		return -EIO;

	for (int tries = 0; tries < 50; tries++) {
		hdr = tx_acquire(l, &desc_idx);
		if (hdr != NULL) {
			hdr->src = src;
			hdr->dst = dst;
			hdr->reserved = 0;
			hdr->len = payload == NULL ? 0u : len;
			hdr->flags = 0;
			if (payload != NULL)
				memcpy(hdr + 1, payload, len);
			tx_commit(l, hdr, desc_idx);
			rc = 0;
			break;
		}
		eas_thread_sleep(2);
	}

	eas_mutex_unlock(&l->tx_lock);
	return rc;
}

/* ---- RX path (peer -> this) ----------------------------------------- */

static void handle_ns_msg(struct rpmsg_link *l, struct rpmsg_hdr *hdr)
{
	struct rpmsg_ns_msg *ns = (struct rpmsg_ns_msg *)(hdr + 1);

	if (hdr->len != sizeof(*ns))
		return;

	if (ns->flags == RPMSG_NS_CREATE) {
		for (struct rpmsg_ept *e = l->epts; e != NULL; e = e->next) {
			if (strncmp(ns->name, e->name, sizeof(ns->name)) != 0)
				continue;

			e->remote_addr = ns->addr;

			/* Bind acknowledgement: the zero-length message
			 * tells the peer its endpoint has a consumer. */
			if (tx_frame(l, e->local_addr, e->remote_addr, NULL, 0) == 0) {
				e->bound = true;
				EAS_LOG_INF(ipc, "endpoint '%s' bound (addr 0x%02x)", e->name,
					    (unsigned)e->remote_addr);
			}
			return;
		}
	} else if (ns->flags == RPMSG_NS_DESTROY) {
		for (struct rpmsg_ept *e = l->epts; e != NULL; e = e->next) {
			if (strncmp(ns->name, e->name, sizeof(ns->name)) == 0)
				e->bound = false;
		}
	}
}

static void rx_process(struct rpmsg_link *l)
{
	bool reposted = false;

	while (l->rx.used->idx != l->rx.used_cons) {
		vr_barrier();

		uint16_t slot = l->rx.used_cons & (uint16_t)(l->rx.num - 1u);
		uint16_t desc_idx = (uint16_t)l->rx.used->ring[slot].id;
		struct rpmsg_hdr *hdr = l->rx.cookies[desc_idx];

		l->rx.used_cons++;

		if (hdr != NULL) {
			if (hdr->dst == RPMSG_NS_EPT_ADDR) {
				handle_ns_msg(l, hdr);
			} else if (hdr->len > 0) {
				for (struct rpmsg_ept *e = l->epts; e != NULL; e = e->next) {
					if (e->local_addr == hdr->dst && e->recv != NULL) {
						e->recv(e, (const void *)(hdr + 1), hdr->len);
						break;
					}
				}
			}
			/* Hand the buffer back and republish it. */
			vr_avail_publish(&l->rx, desc_idx, hdr, l->buf_size, true);
			reposted = true;
		} else {
			vr_desc_free(&l->rx, desc_idx);
		}
	}

	if (reposted && !(l->rx.used->flags & VR_USED_F_NO_NOTIFY))
		mailbox_signal(l->ipc, l->tx_channel);
}

static void mailbox_rx_callback(const struct device *dev, unsigned int channel, void *user_data)
{
	struct rpmsg_link *l = user_data;

	(void)dev;
	(void)channel;

	eas_sem_give(&l->rx_sem);
}

static void rx_thread_entry(void *arg)
{
	struct rpmsg_link *l = arg;

	for (;;) {
		if (eas_sem_take(&l->rx_sem, EAS_SEM_WAIT_FOREVER) != 0)
			continue;
		rx_process(l);
	}
}

/* ---- public API ------------------------------------------------------ */

int rpmsg_link_init(struct rpmsg_link *l, const struct rpmsg_link_cfg *cfg)
{
	uintptr_t rx_vq_addr, tx_vq_addr;

	l->ipc = cfg->ipc;
	l->tx_channel = cfg->tx_channel;
	l->rx_channel = cfg->rx_channel;
	l->shm_base = cfg->shm_base;
	l->shm_size = cfg->shm_size;
	l->buf_size = cfg->buf_size;
	l->epts = NULL;
	l->next_local_addr = RPMSG_LOCAL_ADDR_FIRST;

	if (l->buf_size == 0u)
		return -EINVAL;

	l->num_desc = vr_optimal_num_desc(l->shm_size, l->buf_size);
	if (l->num_desc < 2u || l->num_desc > RPMSG_MAX_DESC)
		return -EINVAL;

	/* The layout formula both sides compute (Zephyr's
	 * vr_shm_configure). */
	l->pool_base = vr_align_up(l->shm_base + STATUS_SIZE);
	rx_vq_addr = l->pool_base + VRING_COUNT * vr_align_up(l->buf_size * l->num_desc);
	tx_vq_addr = vr_align_up(rx_vq_addr + vr_vring_size(l->num_desc));
	if (tx_vq_addr + vr_vring_size(l->num_desc) > l->shm_base + l->shm_size)
		return -EINVAL;

	/* Clear the status word first of all: after a warm reset it
	 * still says DRIVER_OK from the previous session, and the
	 * peer would come up on top of the stale vrings below. */
	sys_write8(l->shm_base, 0);

	/* The driver role zeroes both vrings before first use
	 * (open-amp's virtio_create_virtqueues does this for Zephyr). */
	memset((void *)rx_vq_addr, 0, vr_vring_size(l->num_desc));
	memset((void *)tx_vq_addr, 0, vr_vring_size(l->num_desc));

	/* Bind the queues by ROLE.  Zephyr's ipc_static_vrings vq_setup
	 * places vrings_info[0] at tx_addr and vrings_info[1] at
	 * rx_addr; open-amp's role mapping then makes the ring at
	 * TX_ADDR the HOST's receive queue (rvq: the host posts empty
	 * buffers there for the peer to fill) and the ring at RX_ADDR
	 * the HOST's send queue (svq: the host publishes outgoing
	 * messages there for the peer to consume). */
	vr_vq_init(&l->rx, tx_vq_addr, l->num_desc);
	vr_vq_init(&l->tx, rx_vq_addr, l->num_desc);

	/* Pool halves: RX buffers are posted for the peer to fill;
	 * TX buffers start on the free list. */
	for (unsigned int i = 0; i < l->num_desc; i++) {
		void *rx_buf = (void *)(l->pool_base + i * l->buf_size);
		uint16_t desc_idx = vr_desc_alloc(&l->rx);

		l->rx.cookies[desc_idx] = rx_buf;
		vr_avail_publish(&l->rx, desc_idx, rx_buf, l->buf_size, true);
	}
	for (unsigned int i = 0; i < l->num_desc; i++)
		l->tx_free[i] = (void *)(l->pool_base + (l->num_desc + i) * l->buf_size);
	l->tx_free_cnt = l->num_desc;

	eas_sem_init(&l->rx_sem, 0, 0xFFFF);
	eas_mutex_init(&l->tx_lock);

	eas_thread_create(&l->rx_thread, "rpmsg_rx", cfg->rx_priority, cfg->rx_stack,
			  cfg->rx_stack_size, rx_thread_entry, l);

	mailbox_subscribe(l->ipc, l->rx_channel, mailbox_rx_callback, l);

	/* The shared memory is clean and fully set up: release the
	 * peer from reset now, so it boots straight into a consistent
	 * link instead of racing stale vrings. */
	mailbox_release_peer(l->ipc);

	/* Last: publish DRIVER_OK; the peer's rpmsg_virtio busy-wait
	 * releases and the name-service announcements start flowing. */
	vr_barrier();
	sys_write8(l->shm_base, VIRTIO_CONFIG_STATUS_DRIVER_OK);

	return 0;
}

int rpmsg_ept_open(struct rpmsg_ept *ept, struct rpmsg_link *l, const char *name,
		   rpmsg_recv_cb recv, void *user_data)
{
	ept->name = name;
	ept->recv = recv;
	ept->user_data = user_data;
	ept->link = l;
	ept->remote_addr = 0;
	ept->bound = false;

	ept->local_addr = l->next_local_addr++;
	if (ept->local_addr == RPMSG_NS_EPT_ADDR)
		ept->local_addr = l->next_local_addr++;

	ept->next = l->epts;
	l->epts = ept;

	return 0;
}

int rpmsg_ept_send(struct rpmsg_ept *ept, const void *buf, uint16_t len)
{
	struct rpmsg_link *l = ept->link;

	/* The peer may still be announcing; give the handshake a
	 * moment rather than fail the first send attempt. */
	for (uint32_t t = 0; t < RPMSG_BIND_TIMEOUT_MS && !ept->bound; t += 10u)
		eas_thread_sleep(10);

	/* Still unbound: the peer never answered its name-service
	 * announcement.  Refuse rather than queue a frame to address 0
	 * -- the peer has no endpoint there, nothing ever consumes such
	 * a frame, and the descriptors pile up until the ring is full
	 * and the bind acknowledgement itself can no longer be sent
	 * (observed after a long run of HCI timeouts). */
	if (!ept->bound)
		return -ENOTCONN;

	return tx_frame(l, ept->local_addr, ept->remote_addr, buf, len);
}
