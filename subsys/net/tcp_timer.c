/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP retransmission timing: backoff, RTT estimation, the timer
 *
 * The retransmission-timing policy lives here: per-segment deadlines
 * with exponential backoff (tcp_seg_retransmit), the RFC 6298 RTT
 * estimator feeding the data RTO (tcp_rtt_update), and the periodic
 * sweep (tcp_tmr) that fires expired retransmissions, nudges
 * zero-window peers with persist probes and expires TIME_WAIT
 * sockets.  Socket lifecycle is in tcp.c, segment input in
 * tcp_recv.c, segment output in tcp_send.c, window bookkeeping in
 * tcp_window.c.
 *
 * Every in-flight segment -- whether a SYN, SYN-ACK, or data segment
 * -- is tracked on the socket's @c unacked list, each carrying its
 * own deadline and retry count (the list is kept sorted by deadline).
 * @c tcp_tmr drives retransmission of expired segments via @c
 * dev_output (the frame is already complete from the initial send).
 */

#include <stdbool.h>
#include <stdint.h>

#include <eas/clock.h>
#include <eas/dlist.h>

#include <eas/net/arp.h>
#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/tcp.h>

#include "net.h"
#include "tcp.h"
#include "debug.h"

/* Retransmit one tracked segment now: bump the retry count, re-arm
 * its deadline with backoff, resend it and re-sort the unacked list
 * (kept deadline-ordered) to match. */
void tcp_seg_retransmit(struct tcp_sock *sock, struct tcp_seg *seg, eas_tick_t now)
{
	bool is_syn = (seg->tcp != NULL && (seg->tcp->flags & TCP_SYN));
	eas_tick_t rto =
		is_syn ? TCP_SYN_RTO_TICKS : (sock->rtt_valid ? sock->rto : TCP_DATA_RTO_TICKS);

	seg->rtx_retries++;
	uint8_t shift = seg->rtx_retries > 4 ? 4 : seg->rtx_retries;
	seg->rtx_deadline = now + (rto << shift);

	NET_DBG("rtx :%u seq=%u attempt %u\n", sock->local_port, net_ntohl(seg->tcp->seq),
		seg->rtx_retries);

	/* Only resend frames that actually reached the wire -- and only
	 * the ARP/Ethernet egress needs the test: a segment still parked
	 * in an ARP pending queue has no Ethernet header yet
	 * (net_ethernet_out sets NBUF_FLAG_ETH_HDR when it builds the
	 * frame), and resending it would emit a headerless IP packet.
	 * Through a raw-IP output (the unit-test fake, a future PPP
	 * link) the frame is complete the moment ipv4_output succeeds. */
	bool wire_ready =
		(seg->iface->output != arp_output) || ((seg->nb->flags & NBUF_FLAG_ETH_HDR) != 0);

	if (seg->nb != NULL && seg->tcp != NULL && seg->iface != NULL &&
	    seg->iface->dev_output != NULL && wire_ready) {
		/* The driver contract is one flat frame; a chained
		 * segment (none is built today) is linearized into a
		 * transient clone -- seg->nb keeps its reference and
		 * stays valid for the next retry. */
		if (seg->nb->next == NULL) {
			seg->iface->dev_output(seg->iface->dev, seg->nb->payload, seg->nb->len);
		} else {
			struct nbuf *tx = nbuf_clone(seg->nb);

			if (tx != NULL) {
				seg->iface->dev_output(seg->iface->dev, tx->payload, tx->len);
				nbuf_free(tx);
			}
		}
	}

	/* The new deadline may no longer be the earliest: re-sort. */
	struct dlist_node *after = seg->node.next;
	dlist_remove(&seg->node);

	struct tcp_seg *it;
	for (it = dlist_entry(after, struct tcp_seg, node); &it->node != &sock->unacked.head;
	     it = dlist_entry(it->node.next, struct tcp_seg, node)) {
		if (!CLOCK_EXPIRED(it->rtx_deadline, seg->rtx_deadline))
			break;
	}
	dlist_insert_before(&it->node, &seg->node);
}

/* RFC 6298 round-trip-time estimation.  @p rtt is a fresh sample in
 * ticks from a segment acked on its first transmission.  Lives next
 * to the backoff and RTO selection in tcp_seg_retransmit(): together
 * they are the retransmission-timing policy. */
void tcp_rtt_update(struct tcp_sock *sock, eas_tick_t rtt)
{
	if (!sock->rtt_valid) {
		sock->rtt_valid = true;
		sock->srtt = rtt;
		sock->rttvar = rtt / 2u;
	} else {
		eas_tick_t diff = (rtt > sock->srtt) ? rtt - sock->srtt : sock->srtt - rtt;
		/* RTTVAR = 3/4 RTTVAR + 1/4 |SRTT - RTT|; SRTT = 7/8 SRTT +
		 * 1/8 RTT. */
		sock->rttvar = (sock->rttvar * 3u + diff) / 4u;
		sock->srtt = (sock->srtt * 7u + rtt) / 8u;
	}

	/* RTO = SRTT + 4 * RTTVAR, floored at the configured initial RTO
	 * and capped so a sudden RTT spike cannot overflow the ticks. */
	sock->rto = sock->srtt + 4u * sock->rttvar;
	if (sock->rto < TCP_DATA_RTO_TICKS)
		sock->rto = TCP_DATA_RTO_TICKS;
	else if (sock->rto > TCP_RTO_MAX_TICKS)
		sock->rto = TCP_RTO_MAX_TICKS;
	NET_DBG("rtt :%u sample=%u srtt=%u rttvar=%u rto=%u\n", sock->local_port, rtt, sock->srtt,
		sock->rttvar, sock->rto);
}

/* Retransmission state is fully derived from the unacked list: it is
 * kept sorted by rtx_deadline (earliest first), so a socket has a
 * pending retransmission iff the list is non-empty, and the head is
 * always the next segment to expire. */
static void tcp_rtx_fire(struct tcp_sock *sock)
{
	if (dlist_is_empty(&sock->unacked))
		return;

	eas_tick_t now = eas_tick_get();
	struct tcp_seg *seg, *tmp;

	dlist_for_each_entry_safe(&sock->unacked, seg, tmp, struct tcp_seg, node)
	{
		if (!CLOCK_EXPIRED(seg->rtx_deadline, now))
			break;

		bool is_syn = (seg->tcp != NULL && (seg->tcp->flags & TCP_SYN));
		uint8_t max_retries = is_syn ? TCP_SYN_MAX_RETRIES : TCP_DATA_MAX_RETRIES;

		if (seg->rtx_retries >= max_retries) {
			NET_DBG("rtx: seg seq=%u retries exhausted, giving up\n",
				net_ntohl(seg->tcp->seq));
			tcp_seg_free(seg);
			if (sock->parent != NULL) {
				/* Handshake died on a listener's child: nobody owns
				 * it, so reclaim it.  It would otherwise hold a
				 * backlog slot forever.  tcp_remove() also disarms
				 * the timer and frees the remaining segments. */
				tcp_remove(sock);
			} else {
				/* Same cleanup as a peer reset: everything dropped,
				 * back to CLOSED. */
				tcp_conn_abort(sock);
			}
			return;
		}

		tcp_seg_retransmit(sock, seg, now);
	}
}

void tcp_tmr(void)
{
	eas_tick_t now = eas_tick_get();
	struct tcp_sock *it, *tmp;
	net_lock();
	/* Safe iteration: tcp_rtx_fire may remove an abandoned listener
	 * child once its retransmits are exhausted. */
	dlist_for_each_entry_safe(&tcp_socks, it, tmp, struct tcp_sock, list_node)
	{
		/* TIME_WAIT expiry: the quiet period after the final ACK is
		 * over, the 4-tuple may be reused.  (The queues are empty in
		 * this state, so persist_deadline is free for it.) */
		if (it->state == TCP_TIME_WAIT && CLOCK_EXPIRED(it->persist_deadline, now)) {
			tcp_set_state(it, TCP_CLOSED);
			it->flags &= ~TCP_FLAGS_CONNECTED;
			NET_DBG("time-wait :%u done, closed\n", it->local_port);
			continue;
		}

		/* Zero-window persist probe: nudge the peer for a window
		 * update while payload waits in the unsent queue. */
		if (!dlist_is_empty(&it->unsent) && CLOCK_EXPIRED(it->persist_deadline, now)) {
			tcp_send_persist_probe(it);
			it->persist_deadline = now + TCP_PERSIST_RTO_TICKS;
		}

		if (dlist_is_empty(&it->unacked))
			continue;
		struct tcp_seg *head = dlist_entry(it->unacked.head.next, struct tcp_seg, node);
		if (!CLOCK_EXPIRED(head->rtx_deadline, now))
			continue;
		tcp_rtx_fire(it);
	}
	net_unlock();
}
