/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP window management
 *
 * Pure window bookkeeping, shared by the input and output paths:
 * the window we advertise to the peer, the peer-advertised send
 * window (SND.WND, guarded by SND.WL1/SND.WL2), the sliding of that
 * window as ACKs arrive (retiring acknowledged segments from the
 * unacked list) and the RTT samples that feed the RTO estimate.
 * Functions here compute state and report what happened; driving
 * segment output (e.g. flushing the unsent queue after a slide) is
 * up to the callers.
 */

#include <stdbool.h>
#include <stdint.h>

#include <eas/dlist.h>

#include <eas/net/net.h>
#include <eas/net/tcp.h>

#include "tcp.h"
#include "debug.h"

/* Advertised receive window for @p sock, host byte order.  In-order
 * payload streams straight to the recv callback (nothing buffers),
 * but future segments park in the out-of-order queue --
 * CONFIG_TCP_OOO_QUEUE entries of up to one MSS each.  Advertising
 * more invites a reorder burst the queue could only drop, so the
 * window is bounded by that capacity.  While the last delivery was
 * refused (the owner's queue is full), advertise zero: the peer
 * stops streaming, and its retransmissions of the unacked edge
 * retry the delivery -- a successful one reopens the window. */
uint16_t tcp_window_advertise(const struct tcp_sock *sock)
{
	if (sock->rcv_stalled)
		return 0;

	uint32_t wnd = (uint32_t)CONFIG_TCP_OOO_QUEUE * (uint32_t)CONFIG_TCP_MSS;

	return (wnd >= 0xFFFFu) ? 0xFFFFu : (uint16_t)wnd;
}

/* Open the send window at @p isn: the sequence-space edges every
 * connection starts from (SYN occupies isn, so first data byte is
 * isn + 1).  Called at active open and at listener-fork time.  Also
 * opens the receive-side queues. */
void tcp_window_init(struct tcp_sock *sock, uint32_t isn)
{
	sock->snd_una = isn;
	sock->snd_nxt = isn;
	/* fresh connection: a stale dup-ack run would
	 * fast-retransmit a segment never sent */
	sock->dup_acks = 0;
	sock->rcv_stalled = false;
	dlist_init(&sock->unacked);
	dlist_init(&sock->unsent);
	dlist_init(&sock->ooo);
}

/* Seed the window state from a handshake segment (SYN or SYN-ACK):
 * the receive-window left edge sits just past the peer's ISN, and
 * the peer's advertised window becomes snd_wnd with snd_wl1/snd_wl2
 * recorded so later reordered segments cannot overwrite it.  @p
 * seg_ack is 0 for a bare SYN (it carries no usable ack); @p seg_mss
 * is the peer's MSS option (0 keeps our configured default). */
void tcp_window_seed(struct tcp_sock *sock, uint32_t seg_seq, uint32_t seg_ack, uint32_t seg_wnd,
		     uint16_t seg_mss)
{
	sock->rcv_nxt = seg_seq + 1u;
	sock->snd_wnd = seg_wnd;
	sock->snd_wl1 = seg_seq;
	sock->snd_wl2 = seg_ack;
	if (seg_mss != 0)
		sock->snd_mss = seg_mss;
}

/* RFC 9293 SND.WND update: accept the advertised window only from a
 * segment newer than the one that last set it -- a strictly greater
 * sequence number, or the same sequence number carrying an ack at
 * least as new.  Old or reordered segments must not shrink the
 * window.  The handshake seeds snd_wnd/snd_wl1/snd_wl2 directly.
 * Returns true when the window changed (the caller may then flush
 * queued data through the newly opened space). */
bool tcp_window_update(struct tcp_sock *sock, uint32_t seg_seq, uint32_t seg_ack, uint32_t seg_wnd)
{
	if (TCP_SEQ_LT(sock->snd_wl1, seg_seq) ||
	    (sock->snd_wl1 == seg_seq && TCP_SEQ_LEQ(sock->snd_wl2, seg_ack))) {
		NET_DBG("snd :%u peer window %u -> %u\n", sock->local_port, sock->snd_wnd, seg_wnd);
		bool grew = seg_wnd > sock->snd_wnd;
		sock->snd_wnd = seg_wnd;
		sock->snd_wl1 = seg_seq;
		sock->snd_wl2 = seg_ack;
		return grew;
	}
	return false;
}

/* Slide the send window on @p ack_no.  Only ACKs inside
 * [snd_una, snd_nxt] are accepted; anything older is a duplicate and
 * anything newer is a bogus ack and must not retire data.  Segments
 * fully covered by the ACK leave the unacked list; partial coverage
 * keeps the segment for retransmission.  A run of duplicate acks
 * fast-retransmits the oldest unacked segment instead of waiting for
 * its deadline.  Returns true when the ack was accepted and slid
 * snd_una (the caller may then flush queued data through the newly
 * opened space). */
bool tcp_unacked_ack(struct tcp_sock *sock, uint32_t ack_no, uint16_t seg_plen, uint8_t seg_flags,
		     uint32_t prev_wnd)
{
	if (TCP_SEQ_LT(ack_no, sock->snd_una) || TCP_SEQ_LT(sock->snd_nxt, ack_no))
		return false;

	/* A duplicate ack acknowledges nothing new: leave snd_una and
	 * the retransmit timer alone (re-arming here would point the
	 * timer at an already-expired deadline and fire spurious
	 * retransmissions).  Only a BARE duplicate counts toward fast
	 * retransmit (RFC 9293): no payload, no SYN/FIN, and the window
	 * unchanged from the recorded one -- window updates and
	 * zero-window probe replies are not loss evidence, and counting
	 * them would fire spurious retransmissions.  The third bare
	 * duplicate in a row means the head segment was likely lost. */
	if (ack_no == sock->snd_una) {
		if (seg_plen == 0u && (seg_flags & (TCP_SYN | TCP_FIN)) == 0u &&
		    prev_wnd == sock->snd_wnd && !dlist_is_empty(&sock->unacked) &&
		    ++sock->dup_acks >= 3) {
			struct tcp_seg *head =
				dlist_entry(sock->unacked.head.next, struct tcp_seg, node);
			NET_DBG("fast rtx :%u seq=%u after %u dup acks\n", sock->local_port,
				net_ntohl(head->tcp->seq), sock->dup_acks);
			sock->dup_acks = 0;
			tcp_seg_retransmit(sock, head, eas_tick_get());
		}
		return false;
	}

	sock->dup_acks = 0; /* fresh ack: reset the dup-ack run */

	struct tcp_seg *seg, *tmp;
	unsigned int retired = 0;
	dlist_for_each_entry_safe(&sock->unacked, seg, tmp, struct tcp_seg, node)
	{
		uint32_t seg_end = net_ntohl(seg->tcp->seq) + seg->len;
		if (TCP_SEQ_LEQ(seg_end, ack_no)) {
			/* Karn: only segments acked on their first transmission
			 * give clean RTT samples. */
			if (seg->rtx_retries == 0)
				tcp_rtt_update(sock, eas_tick_get() - seg->first_tx);
			retired++;
			tcp_seg_free(seg);
		}
	}

	/* NET_DBG compiles out without debug: keep the count referenced. */
	(void)retired;
	NET_DBG("ack :%u ack=%u una %u -> %u, %u seg(s) retired\n", sock->local_port, ack_no,
		sock->snd_una, ack_no, retired);
	sock->snd_una = ack_no;
	return true;
}

void tcp_unacked_append(struct tcp_sock *sock, struct tcp_seg *seg, bool is_syn)
{
	eas_tick_t rto = is_syn ? TCP_SYN_RTO_TICKS : TCP_DATA_RTO_TICKS;
	seg->rtx_retries = 0;
	seg->first_tx = eas_tick_get();
	seg->rtx_deadline = seg->first_tx + rto;

	sock->snd_nxt += seg->len;

	struct tcp_seg *it;
	dlist_for_each_entry(&sock->unacked, it, struct tcp_seg, node) {
		if (!CLOCK_EXPIRED(it->rtx_deadline, seg->rtx_deadline))
			break;
	}
	dlist_insert_before(&it->node, &seg->node);
}
