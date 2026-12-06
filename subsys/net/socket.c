/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BSD-style socket API over the raw TCP/UDP layers
 *
 * Bridges the callback-based raw API (net-thread context) to
 * blocking application threads.  Each socket slot owns a semaphore:
 * raw-API callbacks enqueue what arrived and give it, blocked calls
 * take it.  All slot state is owned under the core net lock, which
 * this layer takes and releases internally -- callbacks already run
 * with it held.
 *
 * Raw-callback ownership rules: the accept callback adopts the
 * forked child into its own slot (re-registering its recv with the
 * new slot as argument, replacing the inherited listener slot);
 * segments the queue cannot take are REFUSED, so TCP leaves them
 * unacknowledged and recovers by retransmission.
 */

#include <errno.h>
#include <stdarg.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/config.h>
#include <eas/dlist.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/socket.h>
#include <eas/net/tcp.h>
#include <eas/net/udp.h>
#include <eas/semaphore.h>
#include <eas/thread.h>

#include "memp.h"

/** Maximum number of open sockets. */
#define SOCKET_MAX CONFIG_NET_SOCKET_MAX

/** Receive/accept queue depth per socket. */
#define SOCKET_RXQ CONFIG_NET_SOCKET_RXQ

/** close(): poll ticks while the FIN handshake drains. */
#define SOCKET_CLOSE_POLL_MS 20u
#define SOCKET_CLOSE_POLLS   ((CONFIG_TCP_TIME_WAIT_MS / SOCKET_CLOSE_POLL_MS) + 50u)

/** send(): memory-pressure retry loop bound. */
#define SOCKET_SEND_POLLS 200u

/** One queued TCP segment (offset = bytes already copied out). */
struct sock_rx_ent {
	struct dlist_node node;
	struct nbuf *nb;
	uint16_t offset;
	uint32_t src_ip;   /**< UDP only: sender, network byte order. */
	uint16_t src_port; /**< UDP only: sender, host byte order.    */
};

/** One connection queued on a listener, waiting for accept(). */
struct sock_acc_ent {
	struct dlist_node node;
	struct tcp_sock *tcp;
};

struct sock_slot {
	bool used;
	uint8_t type; /**< SOCK_STREAM or SOCK_DGRAM.            */
	union {
		struct tcp_sock *tcp;
		struct udp_sock *udp;
	};
	struct eas_sem sem;   /**< Wake-up for blocked calls.       */
	struct dlist rxq;     /**< Queued sock_rx_ent.              */
	struct dlist acceptq; /**< Queued sock_acc_ent (listeners). */
	bool nonblocking;     /**< fcntl(O_NONBLOCK).                       */
	uint32_t rcvto_ms;    /**< SO_RCVTIMEO; 0 = wait forever.         */
	uint32_t sndto_ms;    /**< SO_SNDTIMEO; 0 = built-in retry bound. */
	bool tcp_nodelay;     /**< TCP_NODELAY (stored; no Nagle to disable). */
};

static struct sock_slot sockets[SOCKET_MAX];
static bool sockets_ready;

MEMPOOL_DECLARE(sock_rx_pool, SOCKET_RXQ, sizeof(struct sock_rx_ent));
MEMPOOL_DECLARE(sock_acc_pool, SOCKET_MAX, sizeof(struct sock_acc_ent));

/* ---- Slot helpers (callers hold the net lock) --------------------------- */

/* slot_drain() and slot_release() are mutually recursive (closing a
 * listener drains its queued children, releasing their slots). */
static struct sock_slot *slot_by_tcp(const struct tcp_sock *tcp);
static void slot_release(struct sock_slot *slot);

static struct sock_slot *slot_get(int s)
{
	if (s < 0 || s >= SOCKET_MAX || !sockets[s].used)
		return NULL;
	return &sockets[s];
}

static struct sock_slot *slot_alloc(uint8_t type)
{
	struct sock_slot *slot;

	for (int i = 0; i < SOCKET_MAX; i++) {
		slot = &sockets[i];
		if (slot->used)
			continue;
		slot->used = true;
		slot->type = type;
		slot->nonblocking = false;
		slot->rcvto_ms = 0;
		slot->sndto_ms = 0;
		slot->tcp_nodelay = false;
		dlist_init(&slot->rxq);
		dlist_init(&slot->acceptq);
		eas_sem_init(&slot->sem, 0, 0x7FFFu);
		return slot;
	}
	return NULL;
}

static void slot_drain(struct sock_slot *slot)
{
	struct dlist_node *node;

	while ((node = dlist_remove_head(&slot->rxq)) != NULL) {
		struct sock_rx_ent *ent = (struct sock_rx_ent *)node;

		nbuf_free(ent->nb);
		memp_free(MEMPOOL_DESC(sock_rx_pool), ent);
	}
	while ((node = dlist_remove_head(&slot->acceptq)) != NULL) {
		struct sock_acc_ent *ent = (struct sock_acc_ent *)node;
		struct sock_slot *cslot = slot_by_tcp(ent->tcp);

		tcp_remove(ent->tcp);
		/* Children were adopted into their own slots at handshake
		 * time; a never-accepted one would leak its slot here. */
		if (cslot != NULL && cslot != slot)
			slot_release(cslot);
		memp_free(MEMPOOL_DESC(sock_acc_pool), ent);
	}
}

static void slot_release(struct sock_slot *slot)
{
	slot_drain(slot);
	/* Wake anyone blocked on this socket so they re-validate the
	 * descriptor (and fail with -EBADF) instead of sleeping on. */
	eas_sem_give_all(&slot->sem);
	slot->used = false;
}

static struct sock_slot *slot_by_tcp(const struct tcp_sock *tcp)
{
	for (int i = 0; i < SOCKET_MAX; i++) {
		if (sockets[i].used && sockets[i].type == SOCK_STREAM && sockets[i].tcp == tcp)
			return &sockets[i];
	}
	return NULL;
}

/* POSIX implicit bind: the raw stack refuses connect/sendto on an
 * unbound socket, so give it an ephemeral port first (callers hold
 * the net lock; bind takes it recursively).  A no-op when the
 * application bound explicitly -- bind() never leaves local_port 0. */
static net_err_t sock_ensure_bound(struct sock_slot *slot)
{
	if (slot->type == SOCK_STREAM) {
		if (slot->tcp->local_port == 0)
			return tcp_bind(slot->tcp, 0, 0);
	} else if (slot->udp->local_port == 0) {
		return udp_bind(slot->udp, 0, 0);
	}
	return NET_ERR_OK;
}

/* Millisecond option value -> semaphore wait.  0 means "block
 * forever" (a {0,0} timeval restores blocking per POSIX). */
static eas_tick_t sock_timeout_ticks(uint32_t ms)
{
	return (ms == 0) ? EAS_SEM_WAIT_FOREVER : EAS_MS_TO_TICKS(ms);
}

/* ---- sockaddr helpers ---------------------------------------------------- */

static int sock_addr_get(const struct sockaddr *addr, socklen_t addrlen, uint32_t *ip,
			 uint16_t *port)
{
	const struct sockaddr_in *in = (const struct sockaddr_in *)addr;

	if (addr == NULL || addrlen < sizeof(*in) || in->sin_family != AF_INET)
		return -EINVAL;

	*ip = in->sin_addr.s_addr;       /* network byte order. */
	*port = net_ntohs(in->sin_port); /* stack wants host order. */
	return 0;
}

static void sock_addr_put(struct sockaddr *addr, socklen_t *addrlen, uint32_t ip, uint16_t port)
{
	struct sockaddr_in *in = (struct sockaddr_in *)addr;

	if (addr == NULL || addrlen == NULL || *addrlen < sizeof(*in))
		return;

	in->sin_family = AF_INET;
	in->sin_port = net_htons(port);
	in->sin_addr.s_addr = ip;
	memset(in->sin_zero, 0, sizeof(in->sin_zero));
	*addrlen = sizeof(*in);
}

/* ---- Raw-API callbacks (net thread, net lock held) ----------------------- */

static bool sock_tcp_recv_cb(void *arg, struct tcp_sock *tcp, struct nbuf *nb, uint32_t src_ip,
			     uint16_t src_port)
{
	struct sock_rx_ent *ent;
	struct sock_slot *slot = arg;

	(void)src_ip;
	(void)src_port;

	/* A forked child inherits the listener's recv/arg; by the time
	 * it carries payload it has been adopted (see sock_tcp_accept_cb),
	 * so a mismatch means an abandoned pcb -- drop safely. */
	if (slot->tcp != tcp) {
		slot = slot_by_tcp(tcp);
		if (slot == NULL) {
			/* accepted and discarded: keep the
			 * connection's sequence math sane */
			nbuf_free(nb);
			return true;
		}
	}

	ent = memp_alloc(MEMPOOL_DESC(sock_rx_pool));
	if (ent == NULL)
		return false; /* full queue: refused, un-acked, peer retransmits */
	ent->nb = nb;
	ent->offset = 0;
	dlist_append(&slot->rxq, &ent->node);
	eas_sem_give(&slot->sem);
	return true;
}

/* Wake the slot's blocked calls on every connection-state change:
 * closesocket() sleeps on the semaphore instead of polling. */
static void sock_tcp_state_cb(void *arg, struct tcp_sock *tcp)
{
	struct sock_slot *slot = arg;

	(void)tcp;
	eas_sem_give(&slot->sem);
}

static void sock_tcp_accept_cb(void *arg, struct tcp_sock *listener, struct tcp_sock *newsock)
{
	struct sock_acc_ent *ent;
	struct sock_slot *lslot = arg;
	struct sock_slot *slot;

	(void)listener;

	slot = slot_alloc(SOCK_STREAM);
	if (slot == NULL)
		goto drop;
	slot->tcp = newsock;
	/* Re-register: children fork with the listener's recv/arg. */
	tcp_recv(newsock, sock_tcp_recv_cb, slot);
	tcp_state_cb(newsock, sock_tcp_state_cb);

	ent = memp_alloc(MEMPOOL_DESC(sock_acc_pool));
	if (ent == NULL)
		goto drop;
	ent->tcp = newsock;
	dlist_append(&lslot->acceptq, &ent->node);
	eas_sem_give(&lslot->sem);
	return;

drop:
	tcp_remove(newsock);
}

static void sock_udp_recv_cb(void *arg, struct udp_sock *udp, struct nbuf *nb, uint32_t src_ip,
			     uint16_t src_port)
{
	struct sock_rx_ent *ent;
	struct sock_slot *slot = arg;

	(void)udp;

	ent = memp_alloc(MEMPOOL_DESC(sock_rx_pool));
	if (ent == NULL) {
		nbuf_free(nb); /* full queue: datagram dropped. */
		return;
	}
	ent->nb = nb;
	ent->offset = 0;
	ent->src_ip = src_ip;
	ent->src_port = src_port;
	dlist_append(&slot->rxq, &ent->node);
	eas_sem_give(&slot->sem);
}

/* ---- Lifecycle ------------------------------------------------------------ */

int socket(int domain, int type, int protocol)
{
	struct sock_slot *slot;

	(void)protocol;

	if (domain != AF_INET)
		return -EAFNOSUPPORT;
	if (type != SOCK_STREAM && type != SOCK_DGRAM)
		return -EPROTOTYPE;

	net_lock();
	/* Lazy init (net_init() does not know this layer exists). */
	if (!sockets_ready) {
		memp_init(MEMPOOL_DESC(sock_rx_pool));
		memp_init(MEMPOOL_DESC(sock_acc_pool));
		sockets_ready = true;
	}
	slot = slot_alloc((uint8_t)type);
	if (slot == NULL) {
		net_unlock();
		return -ENOMEM;
	}
	if (type == SOCK_STREAM) {
		slot->tcp = tcp_new();
		if (slot->tcp == NULL) {
			slot_release(slot);
			net_unlock();
			return -ENOMEM;
		}
		/* Raw-API contract: a socket delivers nothing until its
		 * recv handler is registered -- do it up front so client
		 * sockets receive after connect() (listeners re-register
		 * the same handler in listen(); accepted children are
		 * re-registered to their own slot on adoption). */
		tcp_recv(slot->tcp, sock_tcp_recv_cb, slot);
		tcp_state_cb(slot->tcp, sock_tcp_state_cb);
	} else {
		slot->udp = udp_new();
		if (slot->udp == NULL) {
			slot_release(slot);
			net_unlock();
			return -ENOMEM;
		}
		udp_recv(slot->udp, sock_udp_recv_cb, slot);
	}
	net_unlock();

	return (int)(slot - sockets);
}

int bind(int s, const struct sockaddr *addr, socklen_t addrlen)
{
	struct sock_slot *slot;
	uint32_t ip;
	uint16_t port;
	net_err_t err;

	if (sock_addr_get(addr, addrlen, &ip, &port) < 0)
		return -EINVAL;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}
	if (slot->type == SOCK_STREAM)
		err = tcp_bind(slot->tcp, ip, port);
	else
		err = udp_bind(slot->udp, ip, port);
	net_unlock();

	return net_err_to_errno(err);
}

int listen(int s, int backlog)
{
	struct sock_slot *slot;
	net_err_t err;

	(void)backlog; /* the stack's CONFIG_TCP_BACKLOG governs. */

	net_lock();
	slot = slot_get(s);
	if (slot == NULL || slot->type != SOCK_STREAM) {
		net_unlock();
		return -EBADF;
	}
	err = tcp_listen(slot->tcp, 0, 0);
	if (err == NET_ERR_OK) {
		tcp_accept(slot->tcp, sock_tcp_accept_cb, slot);
		/* Children fork with the listener's recv/arg; each child
		 * is re-registered to its own slot on adoption. */
		tcp_recv(slot->tcp, sock_tcp_recv_cb, slot);
	}
	net_unlock();

	return net_err_to_errno(err);
}

int accept(int s, struct sockaddr *addr, socklen_t *addrlen)
{
	struct sock_acc_ent *ent;
	struct sock_slot *slot;
	struct tcp_sock *tcp;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL || slot->type != SOCK_STREAM) {
		net_unlock();
		return -EBADF;
	}

	for (;;) {
		ent = (struct sock_acc_ent *)dlist_remove_head(&slot->acceptq);
		if (ent != NULL)
			break;
		{
			bool nb = slot->nonblocking;
			eas_tick_t to = sock_timeout_ticks(slot->rcvto_ms);

			net_unlock();
			if (nb)
				return -EAGAIN;
			if (eas_sem_take(&slot->sem, to) != 0) {
				/* Timed out; report -EBADF if the
				 * listener closed while we waited. */
				net_lock();
				slot = slot_get(s);
				net_unlock();
				return slot == NULL ? -EBADF : -EAGAIN;
			}
		}
		net_lock();
		slot = slot_get(s);
		if (slot == NULL) {
			net_unlock();
			return -EBADF;
		}
	}

	tcp = ent->tcp;
	{
		/* Peer address, descriptor and the queue entry are all
		 * handled under the lock: after the unlock another
		 * thread may close the listener, whose drain releases
		 * the child's slot too -- slot_by_tcp() must not be
		 * called on an unlocked view. */
		uint32_t rip = tcp->remote_ip;
		uint16_t rport = tcp->remote_port;
		struct sock_slot *cslot = slot_by_tcp(tcp);
		int fd;

		memp_free(MEMPOOL_DESC(sock_acc_pool), ent);
		net_unlock();

		if (cslot == NULL)
			return -EBADF; /* released concurrently */
		fd = (int)(cslot - sockets);

		sock_addr_put(addr, addrlen, rip, rport);
		return fd;
	}
}

int connect(int s, const struct sockaddr *addr, socklen_t addrlen)
{
	struct sock_slot *slot;
	uint32_t ip;
	uint16_t port;
	net_err_t err;

	if (sock_addr_get(addr, addrlen, &ip, &port) < 0)
		return -EINVAL;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}
	err = sock_ensure_bound(slot);
	if (err != NET_ERR_OK) {
		net_unlock();
		return net_err_to_errno(err);
	}
	if (slot->type == SOCK_STREAM) {
		bool nb = slot->nonblocking;

		err = tcp_connect(slot->tcp, ip, port);
		net_unlock();
		if (err != NET_ERR_OK)
			return net_err_to_errno(err);

		if (nb) {
			/* The handshake proceeds in the net thread;
			 * completion (or refusal) is observed through
			 * poll()/select() (POLLOUT / POLLERR) or
			 * getsockopt(SO_ERROR). */
			struct sock_slot *cur;
			uint8_t state = TCP_CLOSED;

			net_lock();
			cur = slot_get(s);
			if (cur != NULL)
				state = cur->tcp->state;
			net_unlock();

			return (state == TCP_ESTABLISHED) ? 0 : -EINPROGRESS;
		}

		/* The handshake completes in the net thread; the stack
		 * aborts to CLOSED when its SYN retries run out. */
		for (;;) {
			uint8_t state;

			net_lock();
			slot = slot_get(s);
			if (slot == NULL || slot->type != SOCK_STREAM) {
				net_unlock();
				return -EBADF; /* closed while waiting */
			}
			state = slot->tcp->state;
			net_unlock();
			if (state == TCP_ESTABLISHED)
				return 0;
			if (state == TCP_CLOSED)
				return -ECONNREFUSED;
			eas_thread_sleep(SOCKET_CLOSE_POLL_MS);
		}
	}

	err = udp_connect(slot->udp, ip, port);
	net_unlock();
	return net_err_to_errno(err);
}

/* ---- Send ------------------------------------------------------------------ */

/* Stream send with memory-pressure retries.  The descriptor is
 * re-validated on every attempt and the core lock is released around
 * the wait: sleeping with the net lock held would stall the net
 * thread -- exactly the thread that has to drain the queues and free
 * the buffers we are waiting for.  A concurrent close surfaces as
 * -EBADF, matching recvfrom's re-validation idiom. */
static int sock_stream_send(int s, const void *buf, size_t len)
{
	eas_tick_t start = eas_tick_get();
	unsigned int tries;

	if (len > 0xFFFFu)
		len = 0xFFFFu;

	for (tries = 0;; tries++) {
		struct sock_slot *slot;
		net_err_t err;
		bool nb;
		uint32_t sndto;

		net_lock();
		slot = slot_get(s);
		if (slot == NULL || slot->type != SOCK_STREAM) {
			net_unlock();
			return -EBADF;
		}
		nb = slot->nonblocking;
		sndto = slot->sndto_ms;
		err = tcp_send(slot->tcp, buf, (uint16_t)len);
		net_unlock();

		if (err == NET_ERR_OK)
			return (int)len;
		if (err != NET_ERR_MEM && err != NET_ERR_BUF)
			return net_err_to_errno(err);
		if (nb)
			return -EAGAIN;

		/* SO_SNDTIMEO bounds the whole wait (-EAGAIN on
		 * expiry); without it the built-in poll bound applies
		 * (-ENOMEM, nothing queued). */
		if (sndto != 0) {
			if (CLOCK_EXPIRED(start + EAS_MS_TO_TICKS(sndto), eas_tick_get()))
				return -EAGAIN;
		} else if (tries >= SOCKET_SEND_POLLS) {
			return -ENOMEM;
		}
		eas_thread_sleep(SOCKET_CLOSE_POLL_MS);
	}
}

static int sock_dgram_sendto(int s, const void *buf, size_t len, const struct sockaddr *addr,
			     socklen_t addrlen)
{
	struct sock_slot *slot;
	struct nbuf *nb;
	uint32_t ip = 0;
	uint16_t port = 0;
	net_err_t err;

	if (len > 0xFFFFu)
		return -EMSGSIZE;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL || slot->type != SOCK_DGRAM) {
		net_unlock();
		return slot == NULL ? -EBADF : -EISCONN;
	}

	if (addr != NULL) {
		if (sock_addr_get(addr, addrlen, &ip, &port) < 0) {
			net_unlock();
			return -EINVAL;
		}
	} else if (slot->udp->remote_ip != 0) {
		ip = slot->udp->remote_ip;
		port = slot->udp->remote_port;
	} else {
		net_unlock();
		return -EDESTADDRREQ;
	}

	/* Implicit bind first -- udp_sendto() refuses unbound sockets. */
	err = sock_ensure_bound(slot);
	if (err != NET_ERR_OK) {
		net_unlock();
		return net_err_to_errno(err);
	}

	nb = nbuf_alloc(NET_NBUF_HEADROOM, (uint16_t)len);
	if (nb == NULL) {
		net_unlock();
		return -ENOMEM;
	}
	/* nbuf_put() publishes the payload into nb->len (the raw-API
	 * idiom; a fresh nbuf has len 0 and only capacity). */
	memcpy(nbuf_put(nb, (uint16_t)len), buf, len);

	err = udp_sendto(slot->udp, nb, ip, port);
	net_unlock();
	if (err != NET_ERR_OK)
		nbuf_free(nb); /* still ours on failure. */
	return err == NET_ERR_OK ? (int)len : net_err_to_errno(err);
}

int send(int s, const void *buf, size_t len)
{
	struct sock_slot *slot;
	uint8_t type;

	/* Only pick the protocol branch under the lock: both send
	 * helpers re-validate the descriptor themselves and must run
	 * WITHOUT the core lock held (the stream path waits under
	 * memory pressure). */
	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}
	type = slot->type;
	net_unlock();

	if (type == SOCK_STREAM)
		return sock_stream_send(s, buf, len);
	return sock_dgram_sendto(s, buf, len, NULL, 0);
}

int sendto(int s, const void *buf, size_t len, const struct sockaddr *addr, socklen_t addrlen)
{
	if (addr == NULL)
		return send(s, buf, len);

	return sock_dgram_sendto(s, buf, len, addr, addrlen);
}

/* ---- Receive ---------------------------------------------------------------- */

/* Copy out of the receive queue (caller holds the net lock).  Streams
 * concatenate queued segments; datagrams deliver one per call and drop
 * their tail. */
static int sock_rx_copy(struct sock_slot *slot, void *buf, size_t len, uint32_t *src_ip,
			uint16_t *src_port)
{
	struct dlist_node *node = dlist_peek_head(&slot->rxq);

	if (node == NULL)
		return 0;

	if (slot->type == SOCK_DGRAM) {
		struct sock_rx_ent *ent = (struct sock_rx_ent *)node;
		size_t n = len < ent->nb->len ? len : ent->nb->len;

		dlist_remove_head(&slot->rxq);
		memcpy(buf, nbuf_data(ent->nb, 0), n);
		if (src_ip != NULL)
			*src_ip = ent->src_ip;
		if (src_port != NULL)
			*src_port = ent->src_port;
		nbuf_free(ent->nb);
		memp_free(MEMPOOL_DESC(sock_rx_pool), ent);
		return (int)n;
	}

	/* Stream: fill from as many queued segments as @p len takes. */
	{
		size_t total = 0;

		while (len > 0 && (node = dlist_peek_head(&slot->rxq)) != NULL) {
			struct sock_rx_ent *ent = (struct sock_rx_ent *)node;
			uint16_t avail = ent->nb->len - ent->offset;
			size_t n = len < avail ? len : avail;

			memcpy((uint8_t *)buf + total, nbuf_data(ent->nb, ent->offset), n);
			ent->offset = (uint16_t)(ent->offset + n);
			total += n;
			len -= n;
			if (ent->offset == ent->nb->len) {
				dlist_remove(&ent->node);
				nbuf_free(ent->nb);
				memp_free(MEMPOOL_DESC(sock_rx_pool), ent);
			}
		}
		return (int)total;
	}
}

int recv(int s, void *buf, size_t len)
{
	return recvfrom(s, buf, len, NULL, NULL);
}

int recvfrom(int s, void *buf, size_t len, struct sockaddr *src_addr, socklen_t *addrlen)
{
	struct sock_slot *slot;
	uint32_t src_ip = 0;
	uint16_t src_port = 0;
	int ret;

	if (buf == NULL || len == 0)
		return -EINVAL;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}

	for (;;) {
		ret = sock_rx_copy(slot, buf, len, &src_ip, &src_port);
		if (ret > 0)
			break;

		if (slot->type == SOCK_STREAM) {
			uint8_t state = slot->tcp->state;

			/* Peer's FIN shows as CLOSE_WAIT and later; a
			 * drained queue there is the end of the stream.
			 * CLOSED without our own close means the
			 * connection died (RST / refused). */
			if (state == TCP_CLOSED) {
				ret = -ECONNRESET;
				break;
			}
			if (state >= TCP_CLOSE_WAIT) {
				ret = 0;
				break;
			}
		}

		{
			bool nb = slot->nonblocking;
			eas_tick_t to = sock_timeout_ticks(slot->rcvto_ms);

			net_unlock();
			if (nb)
				return -EAGAIN;
			if (eas_sem_take(&slot->sem, to) != 0) {
				/* Timed out; report -EBADF if the
				 * socket closed while we waited. */
				net_lock();
				slot = slot_get(s);
				net_unlock();
				return slot == NULL ? -EBADF : -EAGAIN;
			}
		}
		net_lock();
		slot = slot_get(s);
		if (slot == NULL) {
			net_unlock();
			return -EBADF;
		}
	}
	net_unlock();

	sock_addr_put(src_addr, addrlen, src_ip, src_port);
	return ret;
}

/* ---- Close ------------------------------------------------------------------- */

int closesocket(int s)
{
	struct sock_slot *slot;
	net_err_t err = NET_ERR_OK;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}

	if (slot->type == SOCK_STREAM) {
		struct tcp_sock *tcp = slot->tcp;

		err = tcp_close(tcp);
		if (err == NET_ERR_OK) {
			/* Graceful close: wait for the FIN handshake to
			 * land in CLOSED (TIME_WAIT dwell included) so
			 * the pcb is safe to release.  The state
			 * callback (sock_tcp_state_cb) gives the slot
			 * semaphore on every transition, so this wakes
			 * promptly; the timed take bounds the total wait
			 * against a lost FIN (never reached on a healthy
			 * peer). */
			eas_tick_t deadline =
				eas_tick_get() +
				EAS_MS_TO_TICKS(SOCKET_CLOSE_POLLS * SOCKET_CLOSE_POLL_MS);

			while (tcp->state != TCP_CLOSED &&
			       (int32_t)(eas_tick_get() - deadline) < 0) {
				net_unlock();
				eas_sem_take(&slot->sem, EAS_MS_TO_TICKS(SOCKET_CLOSE_POLL_MS));
				net_lock();
			}
		} else if (tcp->state == TCP_CLOSED) {
			/* Already dead (peer RST, refused handshake): no
			 * FIN to wait for and nothing left to close --
			 * POSIX close() succeeds; the pcb and slot are
			 * released below either way. */
			err = NET_ERR_OK;
		}
		tcp_remove(tcp);
	} else {
		udp_remove(slot->udp);
	}

	slot_release(slot);
	net_unlock();

	return net_err_to_errno(err);
}

/* ---- fcntl / socket options ----------------------------------------------- */

int eas_fcntl(int s, int cmd, ...)
{
	struct sock_slot *slot;
	int arg = 0;
	va_list ap;
	int ret;

	va_start(ap, cmd);
	if (cmd == F_SETFL)
		arg = va_arg(ap, int);
	va_end(ap);

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}

	switch (cmd) {
		case F_GETFL:
			ret = slot->nonblocking ? O_NONBLOCK : 0;
			break;
		case F_SETFL:
			slot->nonblocking = (arg & O_NONBLOCK) != 0;
			ret = 0;
			break;
		default:
			ret = -EINVAL;
			break;
	}
	net_unlock();

	return ret;
}

/* Milliseconds <-> timeval conversion for the SO_*TIMEO options. */
static uint32_t sock_timeval_ms(const struct timeval *tv)
{
	uint64_t ms = (uint64_t)tv->tv_sec * 1000u + (uint64_t)(tv->tv_usec + 999) / 1000u;

	return (ms > UINT32_MAX) ? UINT32_MAX : (uint32_t)ms;
}

static int sock_put_int(void *optval, socklen_t *optlen, int value)
{
	socklen_t n = *optlen;

	if (n > sizeof(value))
		n = sizeof(value);
	memcpy(optval, &value, n);
	*optlen = n;
	return 0;
}

static int sock_put_timeval(void *optval, socklen_t *optlen, uint32_t ms)
{
	struct timeval tv;

	if (*optlen < sizeof(tv))
		return -EINVAL;
	tv.tv_sec = (long)(ms / 1000u);
	tv.tv_usec = (long)((ms % 1000u) * 1000u);
	memcpy(optval, &tv, sizeof(tv));
	*optlen = sizeof(tv);
	return 0;
}

int setsockopt(int s, int level, int optname, const void *optval, socklen_t optlen)
{
	struct sock_slot *slot;
	int ret;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}

	switch (level) {
		case SOL_SOCKET:
			switch (optname) {
				case SO_RCVTIMEO:
				case SO_SNDTIMEO: {
					const struct timeval *tv = optval;

					if (tv == NULL || optlen < sizeof(*tv) || tv->tv_sec < 0 ||
					    tv->tv_usec < 0) {
						ret = -EINVAL;
						break;
					}
					if (optname == SO_RCVTIMEO)
						slot->rcvto_ms = sock_timeval_ms(tv);
					else
						slot->sndto_ms = sock_timeval_ms(tv);
					ret = 0;
					break;
				}
				default:
					ret = -ENOPROTOOPT;
					break;
			}
			break;

		case IPPROTO_TCP:
			if (slot->type != SOCK_STREAM || optname != TCP_NODELAY) {
				ret = -ENOPROTOOPT;
				break;
			}
			if (optval == NULL || optlen < sizeof(int)) {
				ret = -EINVAL;
				break;
			}
			/* Stored and reported, but a no-op: segments always go
			 * out immediately (the stack has no Nagle algorithm). */
			slot->tcp_nodelay = (*(const int *)optval != 0);
			ret = 0;
			break;

		default:
			ret = -ENOPROTOOPT;
			break;
	}

	net_unlock();
	return ret;
}

int getsockopt(int s, int level, int optname, void *optval, socklen_t *optlen)
{
	struct sock_slot *slot;
	int ret;

	if (optval == NULL || optlen == NULL)
		return -EINVAL;

	net_lock();
	slot = slot_get(s);
	if (slot == NULL) {
		net_unlock();
		return -EBADF;
	}

	switch (level) {
		case SOL_SOCKET:
			switch (optname) {
				case SO_ERROR: {
					/* Derived, nothing stored to clear: a dead
					 * stream connection reports ECONNABORTED until
					 * the socket is gone. */
					int err = 0;

					if (slot->type == SOCK_STREAM &&
					    slot->tcp->state == TCP_CLOSED)
						err = ECONNABORTED;
					ret = sock_put_int(optval, optlen, err);
					break;
				}
				case SO_RCVTIMEO:
					ret = sock_put_timeval(optval, optlen, slot->rcvto_ms);
					break;
				case SO_SNDTIMEO:
					ret = sock_put_timeval(optval, optlen, slot->sndto_ms);
					break;
				default:
					ret = -ENOPROTOOPT;
					break;
			}
			break;

		case IPPROTO_TCP:
			if (slot->type != SOCK_STREAM || optname != TCP_NODELAY) {
				ret = -ENOPROTOOPT;
				break;
			}
			ret = sock_put_int(optval, optlen, slot->tcp_nodelay ? 1 : 0);
			break;

		default:
			ret = -ENOPROTOOPT;
			break;
	}

	net_unlock();
	return ret;
}

/* ---- poll / select --------------------------------------------------------- */

/* Resolve the requested events against the slot's current state
 * (caller holds the net lock). */
static short sock_poll_events(struct sock_slot *slot, short events)
{
	short revents = 0;

	if ((events & POLLIN) != 0) {
		bool readable = dlist_peek_head(&slot->rxq) != NULL;

		if (!readable && slot->type == SOCK_STREAM) {
			uint8_t state = slot->tcp->state;

			/* Peer FIN (CLOSE_WAIT and beyond) reads as
			 * EOF; a dead connection reads as -ECONNRESET
			 * -- both are immediately "readable", the dead
			 * one signals POLLERR as well. */
			if (state >= TCP_CLOSE_WAIT) {
				readable = true;
				if (state == TCP_CLOSED)
					revents |= POLLERR;
			}
		}
		if (readable)
			revents |= POLLIN;
	}

	if ((events & POLLOUT) != 0) {
		bool writable = (slot->type == SOCK_DGRAM) || (slot->tcp->state == TCP_ESTABLISHED);

		if (writable)
			revents |= POLLOUT;
	}

	return revents;
}

int poll(struct pollfd *fds, nfds_t nfds, int timeout)
{
	eas_tick_t deadline = 0;
	bool bounded = (timeout > 0);

	if (fds == NULL || nfds == 0)
		return -EINVAL;

	if (bounded)
		deadline = eas_tick_get() + EAS_MS_TO_TICKS((uint32_t)timeout);

	/* Readiness is re-scanned every SOCKET_CLOSE_POLL_MS: the
	 * layer has no per-socket state-changed callback, so a
	 * sleeping rescan is the connect()-style idiom of this
	 * stack. */
	for (;;) {
		int nready = 0;

		net_lock();
		for (nfds_t i = 0; i < nfds; i++) {
			struct sock_slot *slot = slot_get(fds[i].fd);

			fds[i].revents =
				(slot == NULL) ? POLLNVAL : sock_poll_events(slot, fds[i].events);
			if (fds[i].revents != 0)
				nready++;
		}
		net_unlock();

		if (nready != 0 || timeout == 0)
			return nready;

		if (bounded && CLOCK_EXPIRED(deadline, eas_tick_get()))
			return 0;

		eas_thread_sleep(SOCKET_CLOSE_POLL_MS);
	}
}

int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout)
{
	struct pollfd fds[FD_SETSIZE];
	nfds_t n = 0;
	int to_ms = -1;
	int ret;

	(void)nfds; /* descriptors never reach FD_SETSIZE */

	for (int i = 0; i < FD_SETSIZE; i++) {
		short events = 0;

		if (readfds != NULL && FD_ISSET(i, readfds) != 0)
			events |= POLLIN;
		if (writefds != NULL && FD_ISSET(i, writefds) != 0)
			events |= POLLOUT;

		if (events == 0)
			continue;
		fds[n].fd = i;
		fds[n].events = events;
		fds[n].revents = 0;
		n++;
	}

	if (timeout != NULL) {
		if (timeout->tv_sec < 0 || timeout->tv_usec < 0)
			return -EINVAL;
		to_ms = (int)sock_timeval_ms(timeout);
	}

	ret = poll(fds, n, to_ms);
	if (ret <= 0) {
		/* Timeout (or error): POSIX leaves all sets empty. */
		if (readfds != NULL)
			FD_ZERO(readfds);
		if (writefds != NULL)
			FD_ZERO(writefds);
		if (exceptfds != NULL)
			FD_ZERO(exceptfds);
		return ret;
	}

	{
		int out = 0;

		for (nfds_t i = 0; i < n; i++) {
			if (fds[i].revents == 0)
				continue;

			if ((fds[i].revents & POLLIN) != 0 && readfds != NULL)
				FD_SET(fds[i].fd, readfds);
			if ((fds[i].revents & POLLOUT) != 0 && writefds != NULL)
				FD_SET(fds[i].fd, writefds);
			if ((fds[i].revents & (POLLERR | POLLHUP | POLLNVAL)) != 0 &&
			    exceptfds != NULL)
				FD_SET(fds[i].fd, exceptfds);
			out++;
		}
		return out;
	}
}
