/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP core: sockets and segment pools
 *
 * Socket lifecycle (create / bind / listen / connect / remove), the
 * global socket list and the segment / out-of-order pools live here.
 * The retransmission-timing policy -- per-segment backoff, RTT
 * estimation and the periodic timer sweep -- is in tcp_timer.c;
 * segment input is in tcp_recv.c, segment output -- including the
 * data-send path -- in tcp_send.c, and window bookkeeping in
 * tcp_window.c.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/clock.h>
#include <eas/mm.h>

#include <eas/net/err.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>
#include <eas/net/tcp.h>

#include "memp.h"
#include "net.h"
#include "tcp.h"
#include "debug.h"

#define TCP_SEGS_POOL MEMPOOL_DESC(tcp_segs_pool)

#define TCP_OOO_POOL MEMPOOL_DESC(tcp_ooo_pool)

/* Initial sequence number generator.  A per-boot counter mixed
 * with the tick count and the connection endpoints: no entropy
 * source exists on this kernel, so this is not a full RFC 6528
 * ISN, but mixing the 4-tuple (fork and active open pass the
 * endpoints; tcp_new passes zeros) at least removes the
 * trivially-predictable-next-ISN property across different
 * destinations. */
static uint32_t tcp_iss_counter;

/* Lightweight integer mix (xorshift-multiply): spreads the
 * endpoint bits across the counter's low entropy. */
static uint32_t tcp_iss_mix(uint32_t a, uint32_t b)
{
	uint32_t x = (a * 0x9E3779B9u) ^ (b * 0x85EBCA6Bu);

	x ^= x >> 13;
	x *= 0xC2B2AE35u;
	x ^= x >> 16;
	return x;
}

uint32_t tcp_new_iss(uint32_t local, uint32_t remote)
{
	tcp_iss_counter += 65536u; /* ~64 KiB of sequence space per ISN */
	return tcp_iss_counter + (uint32_t)eas_tick_get() + tcp_iss_mix(local, remote);
}

MEMPOOL_DECLARE(tcp_segs_pool, CONFIG_TCP_SEGPOOL_SIZE, sizeof(struct tcp_seg));
/* Static pool for the out-of-order receive queue: its capacity is
 * the queue cap, so exhaustion simply drops the segment (the peer
 * retransmits) -- no heap, no fragmentation, deterministic. */
MEMPOOL_DECLARE(tcp_ooo_pool, CONFIG_TCP_OOO_QUEUE, sizeof(struct tcp_ooo_entry));

struct dlist tcp_socks = DLIST_INIT(tcp_socks);

struct tcp_seg *tcp_seg_alloc(void)
{
	struct tcp_seg *seg = memp_alloc(TCP_SEGS_POOL);
	if (seg == NULL)
		return NULL;
	dlist_node_init(&seg->node);
	seg->nb = NULL;
	seg->iface = NULL;
	seg->tcp = NULL;
	seg->len = 0;
	seg->rtx_retries = 0;
	return seg;
}

/* Drops any list membership together with the segment's nbuf
 * reference. */
void tcp_seg_free(struct tcp_seg *seg)
{
	if (seg == NULL)
		return;

	if (dlist_node_in_list(&seg->node))
		dlist_remove(&seg->node);

	if (seg->nb != NULL)
		nbuf_free(seg->nb);

	memp_free(TCP_SEGS_POOL, seg);
}

/* Release every buffered segment on teardown: the tracked
 * retransmission queues plus the receive-side out-of-order buffer
 * (whose entries live on a different pool and free path).  Shared by
 * tcp_remove/tcp_conn_abort. */
static void tcp_purge_queues(struct tcp_sock *sock)
{
	struct tcp_seg *seg, *tmp;
	dlist_for_each_entry_safe(&sock->unacked, seg, tmp, struct tcp_seg, node) tcp_seg_free(seg);
	dlist_for_each_entry_safe(&sock->unsent, seg, tmp, struct tcp_seg, node) tcp_seg_free(seg);
	tcp_ooo_flush(sock);
}

/* Tear a connection down after an error (peer reset, retransmit
 * failure): flush the tracked and queued segments, clear connection
 * state and park the socket in CLOSED.  The PCB itself stays on the
 * global list for its owner to release with tcp_remove().  Caller
 * must hold net_lock. */
void tcp_conn_abort(struct tcp_sock *sock)
{
	if (sock == NULL)
		return;

	tcp_purge_queues(sock);
	tcp_set_state(sock, TCP_CLOSED);
	sock->flags &= ~TCP_FLAGS_CONNECTED;
	/* An abort during close (RST in FIN_WAIT_1, rtx exhaustion)
	 * must also drop the closing marker: a stale flag would make
	 * every future tcp_close() on this socket a silent no-op. */
	sock->flags &= ~TCP_FLAGS_CLOSING;
	sock->remote_ip = 0;
	sock->remote_port = 0;
}

/* ---- Out-of-order entry pool (recv.c's receive queue) ------------------ */

struct tcp_ooo_entry *tcp_ooo_alloc(void)
{
	return memp_alloc(TCP_OOO_POOL);
}

void tcp_ooo_free(struct tcp_ooo_entry *e)
{
	memp_free(TCP_OOO_POOL, e);
}

/* ---- Socket lifecycle -------------------------------------------------- */

void tcp_init(void)
{
	dlist_init(&tcp_socks);
	tcp_iss_counter = 0;
	memp_init(TCP_SEGS_POOL);
	memp_init(TCP_OOO_POOL);
}

struct tcp_sock *tcp_new(void)
{
	struct tcp_sock *sock = eas_calloc(1, sizeof(*sock));
	if (sock == NULL)
		return NULL;
	dlist_node_init(&sock->list_node);
	tcp_window_init(sock, tcp_new_iss(0, 0)); /* endpoints: refined at fork/connect */
	sock->snd_mss = CONFIG_TCP_MSS;
	sock->state = TCP_CLOSED;
	return sock;
}

void tcp_remove(struct tcp_sock *sock)
{
	if (sock == NULL)
		return;
	net_lock();
	/* Detach the state hook first: after the free, a late
	 * transition would fire a callback into freed memory. */
	sock->state_cb = NULL;
	tcp_purge_queues(sock);

	/* A listener going away: its handshaking children (SYN_RCVD) can
	 * never be claimed anymore -- reclaim them outright.  Established
	 * children are already detached (parent NULL) and keep living. */
	struct tcp_sock *it, *tmp;
	dlist_for_each_entry_safe(&tcp_socks, it, tmp, struct tcp_sock, list_node)
	{
		if (it->parent != sock)
			continue;
		if (it->state == TCP_SYN_RCVD) {
			NET_DBG("listen :%u removed, reclaim handshaking child :%u\n",
				sock->local_port, it->local_port);
			tcp_remove(it);
		} else {
			it->parent = NULL;
		}
	}

	if (dlist_node_in_list(&sock->list_node))
		dlist_remove(&sock->list_node);
	eas_free(sock);
	net_unlock();
}

bool tcp_port_in_use(uint16_t port, uint32_t ip)
{
	struct tcp_sock *it;
	dlist_for_each_entry(&tcp_socks, it, struct tcp_sock, list_node) {
		/* A CLOSED socket holds no connection state: its port may be
		 * reused immediately. */
		if (it->state == TCP_CLOSED)
			continue;
		if (it->local_port == port && (it->local_ip == 0 || ip == 0 || it->local_ip == ip))
			return true;
	}
	return false;
}

net_err_t tcp_bind(struct tcp_sock *sock, uint32_t ip, uint16_t port)
{
	if (sock == NULL)
		return NET_ERR_ARG;
	if (dlist_node_in_list(&sock->list_node))
		return NET_ERR_USE; /* already bound / listening */

	net_lock();
	if (port == 0) {
		port = net_ephemeral_port();
		if (port == 0) {
			net_unlock();
			return NET_ERR_USE;
		}
	} else {
		if (tcp_port_in_use(port, ip)) {
			net_unlock();
			return NET_ERR_USE;
		}
	}

	sock->local_ip = ip;
	sock->local_port = port;
	dlist_append(&tcp_socks, &sock->list_node);
	net_unlock();
	return NET_ERR_OK;
}

net_err_t tcp_listen(struct tcp_sock *sock, uint32_t ip, uint16_t port)
{
	net_err_t err;

	if (sock == NULL)
		return NET_ERR_ARG;

	net_lock();
	/* Bind+listen in one for fresh sockets; an already-bound socket
	 * (application bind()ed first) just flips to LISTEN on its own
	 * endpoints -- rebinding would fail with NET_ERR_USE. */
	if (dlist_node_in_list(&sock->list_node))
		err = NET_ERR_OK; /* already bound */
	else
		err = tcp_bind(sock, ip, port); /* recursive lock */
	if (err == NET_ERR_OK)
		tcp_set_state(sock, TCP_LISTEN);
	net_unlock();
	return err;
}

void tcp_accept(struct tcp_sock *sock, tcp_accept_fn accept, void *arg)
{
	if (sock == NULL)
		return;
	net_lock();
	sock->accept = accept;
	sock->arg = arg;
	net_unlock();
}

net_err_t tcp_connect(struct tcp_sock *sock, uint32_t ip, uint16_t port)
{
	if (sock == NULL)
		return NET_ERR_ARG;

	net_lock();
	if (sock->local_port == 0) {
		net_unlock();
		return NET_ERR_VAL; /* must be bound first */
	}
	sock->flags &= ~TCP_FLAGS_CLOSING; /* fresh connection: no stale close */
	sock->remote_ip = ip;
	sock->remote_port = port;

	/* Active open: pick our ISN (mixed with the 4-tuple), send
	 * SYN, move to SYN_SENT. */
	tcp_window_init(sock, tcp_new_iss(sock->local_ip ^ sock->local_port, ip ^ port));
	net_err_t err = tcp_send_con_sync(sock);
	if (err != NET_ERR_OK) {
		sock->remote_ip = 0;
		sock->remote_port = 0;
	}
	net_unlock();
	return err;
}

void tcp_disconnect(struct tcp_sock *sock)
{
	if (sock == NULL)
		return;
	net_lock();
	sock->remote_ip = 0;
	sock->remote_port = 0;
	sock->flags &= ~TCP_FLAGS_CONNECTED;
	net_unlock();
}

net_err_t tcp_close(struct tcp_sock *sock)
{
	if (sock == NULL)
		return NET_ERR_ARG;

	net_lock();
	/* A close() that had to queue its FIN behind unsent data leaves
	 * TCP_FLAGS_CLOSING set: repeated calls are no-ops until the
	 * FIN is actually on the wire. */
	if (sock->flags & TCP_FLAGS_CLOSING) {
		net_unlock();
		return NET_ERR_OK;
	}

	switch (sock->state) {
		case TCP_ESTABLISHED:
		case TCP_CLOSE_WAIT:
			break; /* closeable: FIN below */

		case TCP_FIN_WAIT_1:
		case TCP_FIN_WAIT_2:
		case TCP_CLOSING:
		case TCP_LAST_ACK:
		case TCP_TIME_WAIT:
			net_unlock();
			return NET_ERR_OK; /* already closing */

		default:
			net_unlock();
			return NET_ERR_CONN; /* no connection to close */
	}

	/* Closing: refuse further application data -- anything queued
	 * behind the FIN could never be delivered. */
	sock->flags |= TCP_FLAGS_CLOSING;

	/* Push out whatever the window admits so the FIN follows the
	 * data. */
	tcp_send_flush_unsent(sock);

	if (dlist_is_empty(&sock->unsent)) {
		/* All data gone (or was never queued): send the FIN tracked
		 * right now, after everything in flight.  The state advances
		 * immediately: FIN_WAIT_1/LAST_ACK mean the FIN is on the
		 * wire. */
		net_err_t err = tcp_send_tracked_ctl(sock, TCP_FIN | TCP_ACK, sock->snd_nxt,
						     sock->rcv_nxt, 0);
		if (err != NET_ERR_OK) {
			net_unlock();
			return err;
		}
		tcp_set_state(sock,
			      (sock->state == TCP_ESTABLISHED) ? TCP_FIN_WAIT_1 : TCP_LAST_ACK);
	} else {
		/* Data still queued (window full): append the FIN behind
		 * it.  The state stays ESTABLISHED/CLOSE_WAIT until the
		 * flush loop actually transmits the FIN -- entering
		 * FIN_WAIT_1/LAST_ACK early would let the next ack
		 * advance us to FIN_WAIT_2/CLOSED with data still
		 * unsent. */
		struct tcp_seg *seg = tcp_seg_alloc();
		if (seg == NULL) {
			net_unlock();
			return NET_ERR_MEM;
		}
		seg->nb = nbuf_alloc(NET_NBUF_HEADROOM, 0);
		if (seg->nb == NULL) {
			tcp_seg_free(seg);
			net_unlock();
			return NET_ERR_MEM;
		}
		seg->len = 1; /* FIN consumes a sequence number */
		seg->flags = TCP_FIN | TCP_ACK;
		dlist_append(&sock->unsent, &seg->node);
	}

	NET_DBG("close :%u -> %s\n", sock->local_port,
		sock->flags & TCP_FLAGS_CLOSING && sock->state != TCP_FIN_WAIT_1 &&
				sock->state != TCP_LAST_ACK
			? "fin queued"
			: (sock->state == TCP_FIN_WAIT_1 ? "fin-wait-1" : "last-ack"));
	net_unlock();
	return NET_ERR_OK;
}

void tcp_recv(struct tcp_sock *sock, tcp_recv_fn recv, void *arg)
{
	if (sock == NULL)
		return;
	net_lock();
	sock->recv = recv;
	sock->arg = arg;
	net_unlock();
}

void tcp_state_cb(struct tcp_sock *sock, tcp_state_fn cb)
{
	if (sock == NULL)
		return;
	net_lock();
	sock->state_cb = cb;
	net_unlock();
}

void tcp_set_state(struct tcp_sock *sock, enum tcp_state state)
{
	if (sock == NULL || sock->state == (uint8_t)state)
		return;
	sock->state = (uint8_t)state;
	NET_DBG("state :%u -> %d\n", sock->local_port, (int)state);
	if (sock->state_cb != NULL)
		sock->state_cb(sock->arg, sock);
}
