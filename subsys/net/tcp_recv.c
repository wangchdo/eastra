/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP segment input
 *
 * Owns the whole receive path: demultiplexes incoming segments by
 * 4-tuple (falling back to a LISTEN socket), drives the handshake
 * state machine, and handles established-connection payload --
 * in-order delivery to the socket's recv callback, out-of-order
 * queueing, re-acks and the receive-window updates.  When an
 * accepted ack or a window update reopens send space, queued unsent
 * data is flushed here as well.
 *
 * Segments no connection wants -- and unacceptable ACKs during active
 * open -- are answered with a RST; received RSTs abort the
 * connection.
 */

#include <stdbool.h>
#include <stdint.h>

#include <eas/clock.h>
#include <eas/dlist.h>

#include <eas/net/checksum.h>
#include <eas/net/err.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>
#include <eas/net/tcp.h>

#include "tcp.h"
#include "debug.h"

/* ---- RST replies --------------------------------------------------------- */

/* Answer a segment no connection wants with a RST (RFC 9293
 * 3.10.7.1).  For a segment carrying an ack, quote it as our
 * sequence number; otherwise ack the segment's sequence space so the
 * peer knows which segment was refused.  Never answer a RST, and
 * never answer broadcast/multicast frames.  The reply reuses @p nb
 * in place: the received payload is dropped (a RST is header-only)
 * and the TCP header space pulled on ingress is pushed back for the
 * new header.  Consumes @p nb either way. */
static void tcp_reply_rst(struct nbuf *nb, uint32_t src_ip, uint32_t dst_ip, uint16_t src_port,
			  uint16_t dst_port, uint8_t flags, uint32_t seg_seq, uint32_t seg_ack,
			  uint16_t seg_len)
{
	if ((flags & TCP_RST) || (nb->flags & (NBUF_FLAG_BROADCAST | NBUF_FLAG_MULTICAST))) {
		nbuf_free(nb);
		return;
	}

	NET_DBG("no conn for %08x:%u -> %08x:%u: rst reply\n", net_ntohl(src_ip), src_port,
		net_ntohl(dst_ip), dst_port);

	if (nb->len > 0)
		nbuf_pull(nb, nb->len);

	if (flags & TCP_ACK)
		tcp_send_untracked_ctl(dst_ip, dst_port, src_ip, src_port, TCP_RST, seg_ack, 0, 0,
				       nb);
	else
		tcp_send_untracked_ctl(dst_ip, dst_port, src_ip, src_port, TCP_RST | TCP_ACK, 0,
				       seg_seq + seg_len, 0, nb);
}

/* ---- Receive data path (payload delivery + out-of-order queue) ---------- */

/* Caller must hold net_lock.  Deliver up to @p seg_end: the recv
 * callback's verdict gates the ack.  Accepted payload advances
 * rcv_nxt and is acknowledged; refused payload (a full receive
 * queue, typically) is left un-acked with @p nb untouched -- the
 * caller frees or keeps it buffered, and the peer retransmits.
 * Nothing is ever acknowledged before its owner holds it. */
static bool tcp_deliver(struct tcp_sock *sock, struct nbuf *nb, uint32_t seg_end)
{
	if (sock->recv != NULL) {
		if (!sock->recv(sock->arg, sock, nb, sock->remote_ip, sock->remote_port)) {
			sock->rcv_stalled = true;
			return false;
		}
	} else {
		/* Nobody listening: accepted and discarded (a raw-API
		 * socket without a recv callback opted out). */
		nbuf_free(nb);
	}
	sock->rcv_stalled = false;

	sock->rcv_nxt = seg_end;
	NET_DBG("rcv :%u in-order rcv_nxt -> %u\n", sock->local_port, sock->rcv_nxt);
	tcp_send_untracked_ctl(sock->local_ip, sock->local_port, sock->remote_ip, sock->remote_port,
			       TCP_ACK, sock->snd_nxt, sock->rcv_nxt, tcp_window_advertise(sock),
			       NULL);
	return true;
}

/* Caller must hold net_lock.  The peer's FIN landed in order right
 * behind the payload: consume its sequence number, acknowledge it,
 * and run the state transition of the current state (passive close,
 * or the simultaneous-close variants). */
static void tcp_fin_received(struct tcp_sock *sock)
{
	sock->rcv_nxt++;

	tcp_send_untracked_ctl(sock->local_ip, sock->local_port, sock->remote_ip, sock->remote_port,
			       TCP_ACK, sock->snd_nxt, sock->rcv_nxt, tcp_window_advertise(sock),
			       NULL);
	switch (sock->state) {
		case TCP_ESTABLISHED:
			NET_DBG("established :%u fin from peer -> close-wait\n", sock->local_port);
			tcp_set_state(sock, TCP_CLOSE_WAIT);
			break;
		case TCP_FIN_WAIT_1:
			NET_DBG("fin-wait-1 :%u fin from peer -> closing\n", sock->local_port);
			tcp_set_state(sock, TCP_CLOSING);
			break;
		case TCP_FIN_WAIT_2:
			NET_DBG("fin-wait-2 :%u fin from peer -> time-wait\n", sock->local_port);
			tcp_set_state(sock, TCP_TIME_WAIT);
			sock->persist_deadline = eas_tick_get() + TCP_TIME_WAIT_TICKS;
			break;
		default:
			break;
	}
}

/* Free every buffered out-of-order segment. */
void tcp_ooo_flush(struct tcp_sock *sock)
{
	struct tcp_ooo_entry *e, *tmp;
	dlist_for_each_entry_safe(&sock->ooo, e, tmp, struct tcp_ooo_entry, node)
	{
		nbuf_free(e->nb);
		tcp_ooo_free(e);
	}
	dlist_init(&sock->ooo);
}

/* Caller must hold net_lock.  Deliver queued segments that the
 * advance of rcv_nxt just unblocked.  A queued FIN follows its
 * payload through the same transition as the in-order path. */
static void tcp_ooo_drain(struct tcp_sock *sock)
{
	struct tcp_ooo_entry *e;

	while (!dlist_is_empty(&sock->ooo)) {
		e = dlist_entry(sock->ooo.head.next, struct tcp_ooo_entry, node);
		if (e->seq != sock->rcv_nxt)
			break;

		if (!tcp_deliver(sock, e->nb, e->seq + e->len))
			break; /* refused: the entry stays queued, retry later */

		bool fin = (e->flags & TCP_FIN) != 0;

		dlist_remove(&e->node);
		tcp_ooo_free(e);
		if (fin)
			tcp_fin_received(sock);
	}
}

/* Caller must hold net_lock.  Buffer a future segment (sorted by
 * sequence; duplicates and overlaps dropped).  The ooo pool's
 * capacity is the queue cap, so allocation failure means the queue
 * is full.  Consumes @p nb on success; on failure the caller frees
 * it. */
static bool tcp_ooo_queue(struct tcp_sock *sock, uint32_t seg_seq, struct nbuf *nb, uint16_t len,
			  uint8_t flags)
{
	struct tcp_ooo_entry *e, *prev = NULL;

	dlist_for_each_entry(&sock->ooo, e, struct tcp_ooo_entry, node) {
		if (e->seq == seg_seq)
			return false; /* already buffered */
		if (e->seq > seg_seq)
			break;
		prev = e;
	}

	/* Overlap with the preceding/following entry: drop. */
	if (prev != NULL && prev->seq + prev->len > seg_seq)
		return false;
	if (&e->node != &sock->ooo.head && seg_seq + len > e->seq)
		return false;

	struct tcp_ooo_entry *new = tcp_ooo_alloc();
	if (new == NULL)
		return false; /* queue full: drop, the peer retransmits */
	new->nb = nb;
	new->seq = seg_seq;
	new->len = len;
	new->flags = flags &TCP_FIN;

	if (prev != NULL)
		dlist_insert_after(&prev->node, &new->node);
	else
		dlist_prepend(&sock->ooo, &new->node);
	return true;
}

/* Consume an inbound data segment: in-order payload is acknowledged
 * and delivered (splicing any out-of-order segments the advance
 * unblocks), future payload is buffered (a trailing FIN rides
 * along in the entry), old payload is re-acked and dropped.
 * Consumes @p nb in every case. */
static void tcp_input_data(struct tcp_sock *sock, uint32_t seg_seq, struct nbuf *nb, uint8_t flags)
{
	uint32_t len = nb->len;

	if (len == 0) {
		nbuf_free(nb);
		return;
	}

	if (seg_seq == sock->rcv_nxt) {
		if (!tcp_deliver(sock, nb, seg_seq + len)) {
			/* Refused at the receive edge (queue full): drop
			 * the buffer and re-ack the unchanged edge -- a
			 * duplicate ack from the peer's view.  rcv_nxt
			 * does not move until the queue has room, and
			 * the peer's retransmission retries the
			 * delivery. */
			nbuf_free(nb);
			tcp_send_untracked_ctl(sock->local_ip, sock->local_port, sock->remote_ip,
					       sock->remote_port, TCP_ACK, sock->snd_nxt,
					       sock->rcv_nxt, tcp_window_advertise(sock), NULL);
			return;
		}
		tcp_ooo_drain(sock);
		return;
	}

	if (TCP_SEQ_LT(seg_seq, sock->rcv_nxt)) {
		/* Old or duplicated payload: nothing to buffer -- re-ack so
		 * the peer's retransmission stops. */
		NET_DBG("rcv :%u duplicate seq=%u (rcv_nxt=%u), re-ack\n", sock->local_port,
			seg_seq, sock->rcv_nxt);
		tcp_send_untracked_ctl(sock->local_ip, sock->local_port, sock->remote_ip,
				       sock->remote_port, TCP_ACK, sock->snd_nxt, sock->rcv_nxt,
				       tcp_window_advertise(sock), NULL);
		nbuf_free(nb);
		return;
	}

	/* Future payload: hold it until the gap fills.  Either way,
	 * answer with the current left edge (a dup ack from the peer's
	 * point of view -- its fast retransmit will fill our gap). */
	bool queued = tcp_ooo_queue(sock, seg_seq, nb, len, flags);
	if (!queued)
		nbuf_free(nb);
	NET_DBG("rcv :%u out-of-order seq=%u expected=%u, %s\n", sock->local_port, seg_seq,
		sock->rcv_nxt, queued ? "queued" : "dropped");
	tcp_send_untracked_ctl(sock->local_ip, sock->local_port, sock->remote_ip, sock->remote_port,
			       TCP_ACK, sock->snd_nxt, sock->rcv_nxt, tcp_window_advertise(sock),
			       NULL);
}

/* ---- MSS option --------------------------------------------------------- */

/* Extract the peer's MSS option from @p tcp's header (@p hdr_len
 * includes options).  0 when absent or malformed. */
static uint16_t tcp_parse_mss(const struct tcp_hdr *tcp, uint16_t hdr_len)
{
	const uint8_t *opt = (const uint8_t *)tcp + TCP_HDR_LEN;
	uint16_t opt_len = hdr_len - TCP_HDR_LEN;
	uint16_t i = 0;

	while (i + 1u < opt_len) {
		uint8_t kind = opt[i];
		if (kind == 0u)
			break; /* end of options */
		if (kind == 1u) {
			i++;
			continue; /* no-op */
		}
		if (i + 2u > opt_len)
			break;
		uint8_t len = opt[i + 1u];
		if (len < 2u || i + len > opt_len)
			break;
		if (kind == 2u && len == 4u)
			return (uint16_t)((uint16_t)opt[i + 2u] << 8 | opt[i + 3u]);
		i += len;
	}
	return 0;
}

/* ---- Handshake reactions ----------------------------------------------- */

/* Active open completed: the SYN-ACK is acknowledged, the SYN leaves
 * the unacked list and the connection is established. */
static void tcp_active_open_ack(struct tcp_sock *sock, uint32_t seg_seq, uint32_t seg_ack,
				uint32_t seg_wnd, uint16_t seg_mss)
{
	if (sock == NULL)
		return;

	tcp_window_seed(sock, seg_seq, seg_ack, seg_wnd, seg_mss);
	tcp_set_state(sock, TCP_ESTABLISHED);
	NET_DBG("active open complete: local :%u <-> peer %08x:%u rcv_nxt=%u\n", sock->local_port,
		net_ntohl(sock->remote_ip), sock->remote_port, sock->rcv_nxt);
	tcp_unacked_ack(sock, seg_ack, 0, 0, 0);

	tcp_send_untracked_ctl(sock->local_ip, sock->local_port, sock->remote_ip, sock->remote_port,
			       TCP_ACK, sock->snd_nxt, sock->rcv_nxt, tcp_window_advertise(sock),
			       NULL);
}

/* Simultaneous open: answer an incoming SYN on our SYN_SENT socket
 * with a tracked SYN-ACK of our own. */
static void tcp_simultaneous_open_ack(struct tcp_sock *sock, uint32_t seg_seq, uint32_t seg_wnd,
				      uint16_t seg_mss)
{
	if (sock == NULL)
		return;

	/* Bare SYN: carries no usable ack, so snd_wl2 stays zero. */
	tcp_window_seed(sock, seg_seq, 0, seg_wnd, seg_mss);
	NET_DBG("simultaneous open: syn-ack from :%u\n", sock->local_port);
	net_err_t err = tcp_send_tracked_ctl(sock, TCP_SYN | TCP_ACK, sock->snd_una, sock->rcv_nxt,
					     CONFIG_TCP_MSS);
	if (err == NET_ERR_OK)
		tcp_set_state(sock, TCP_SYN_RCVD);
}

/* Caller must hold net_lock.  Number of a listener's children still
 * attached: connections still handshaking, plus established ones the
 * listener's accept callback has not claimed (none is registered, or
 * the callback keeps ownership tied to the listener).  This is the
 * population bounded by CONFIG_TCP_BACKLOG.  Children are
 * detached (parent cleared) when handed to the accept callback. */
static unsigned int tcp_backlog_count(struct tcp_sock *listener)
{
	unsigned int pending = 0;
	struct tcp_sock *it;
	dlist_for_each_entry(&tcp_socks, it, struct tcp_sock, list_node) {
		if (it->parent == listener)
			pending++;
	}
	return pending;
}

/* Passive open: a SYN reached a LISTEN socket.  Fork a child that
 * owns the client's 4-tuple, records @p listener as its parent, and
 * answers with a SYN-ACK (tracked for retransmission).  Ignores
 * drops the SYN silently when the listener is at its backlog limit
 * or the child cannot be created.  Callers pre-filter: @p listener
 * is non-NULL and the segment is a SYN.  Caller must hold
 * net_lock. */
static void tcp_handle_listen(struct tcp_sock *listener, uint32_t src_ip, uint16_t src_port,
			      uint32_t seg_seq, uint32_t seg_wnd, uint16_t seg_mss)
{
	if (listener->accept == NULL) {
		/* No accept callback registered: a forked child could
		 * never be claimed.  Drop the SYN silently (same policy
		 * as a full backlog); clients retry. */
		NET_DBG("listen :%u no accept cb, dropping SYN from %08x:%u\n",
			listener->local_port, net_ntohl(src_ip), src_port);
		return;
	}

	if (tcp_backlog_count(listener) >= CONFIG_TCP_BACKLOG) {
		/* At capacity: drop the SYN silently.  An RST would make
		 * well-behaved clients fail immediately; dropping lets them
		 * retry once a slot frees up. */
		NET_DBG("listen :%u backlog full, dropping SYN from %08x:%u\n",
			listener->local_port, net_ntohl(src_ip), src_port);
		return;
	}

	/* Fork a new socket so the LISTEN socket stays available for
	 * further connections.  The child inherits the local endpoint
	 * and recv callback. */
	struct tcp_sock *child = tcp_new();
	if (child == NULL)
		return;

	child->local_ip = listener->local_ip;
	child->local_port = listener->local_port;
	child->parent = listener;
	child->recv = listener->recv;
	child->arg = listener->arg;
	child->remote_ip = src_ip;
	child->remote_port = src_port;
	/* Re-pick the ISN now that the 4-tuple is known (the endpoint
	 * mix removes predictability across destinations), then seed
	 * the window state from the client's SYN (it carries no ack,
	 * so snd_wl2 stays zero). */
	tcp_window_init(child,
			tcp_new_iss(listener->local_ip ^ listener->local_port, src_ip ^ src_port));
	tcp_window_seed(child, seg_seq, 0, seg_wnd, seg_mss);
	dlist_append(&tcp_socks, &child->list_node);

	net_err_t err = tcp_send_tracked_ctl(child, TCP_SYN | TCP_ACK, child->snd_una,
					     child->rcv_nxt, CONFIG_TCP_MSS);
	if (err == NET_ERR_OK) {
		tcp_set_state(child, TCP_SYN_RCVD);
		NET_DBG("listen :%u forked child for %08x:%u, syn-ack isn=%u rcv_nxt=%u\n",
			listener->local_port, net_ntohl(src_ip), src_port, child->snd_una,
			child->rcv_nxt);
	} else {
		NET_DBG("listen :%u syn-ack failed (%d), dropping child\n", listener->local_port,
			err);
		tcp_remove(child);
	}
}

/* ---- State machine ------------------------------------------------------ */

/* State-machine handling.  Active open (SYN_SENT), passive open
 * (SYN_RCVD) and data transfer (ESTABLISHED).  LISTEN sockets never
 * reach here: tcp_input routes them to tcp_handle_listen().
 *
 * @p nb carries the received segment with the TCP header in place.
 * The in-order data path strips the header and hands ownership to
 * the recv callback, returning true so the caller does not free it;
 * every other path leaves the buffer with the caller.  Caller must
 * hold net_lock.  @p sock is not referenced after a child-discard
 * path removes it. */
static bool tcp_handle_state(struct tcp_sock *sock, uint8_t flags, uint32_t seg_seq,
			     uint32_t seg_ack, uint32_t seg_wnd, uint16_t seg_mss, struct nbuf *nb)
{
	switch (sock->state) {
		case TCP_SYN_SENT:
			if (flags & TCP_RST) {
				/* Connection refused: only a reset that acknowledges our
				 * SYN kills the connection (RFC 9293 3.10.7.3); the rest
				 * are stale and ignored. */
				if (seg_ack == sock->snd_nxt) {
					NET_DBG("syn_sent :%u refused by peer, closing\n",
						sock->local_port);
					tcp_conn_abort(sock);
				} else {
					NET_DBG("syn_sent :%u stale rst (ack=%u), ignored\n",
						sock->local_port, seg_ack);
				}
			} else if ((flags & TCP_ACK) && seg_ack != sock->snd_nxt) {
				/* Unacceptable ack: no connection exists for this
				 * 4-tuple -- tell the peer (RFC 9293 3.10.7.3).  The
				 * reply reuses the received buffer; consumes nb. */
				NET_DBG("syn_sent: bad ack %u (snd_nxt %u), rst\n", seg_ack,
					sock->snd_nxt);
				tcp_reply_rst(nb, sock->local_ip, sock->remote_ip, sock->local_port,
					      sock->remote_port, flags, seg_seq, seg_ack, 0);
				return true;
			} else if ((flags & TCP_SYN) && (flags & TCP_ACK) &&
				   seg_ack == sock->snd_nxt) {
				/* Expect SYN-ACK from the server. */
				tcp_active_open_ack(sock, seg_seq, seg_ack, seg_wnd, seg_mss);
			} else if ((flags & TCP_SYN) && !(flags & TCP_ACK)) {
				tcp_simultaneous_open_ack(sock, seg_seq, seg_wnd, seg_mss);
			}
			break;

		case TCP_SYN_RCVD:
			/* Expect the ACK to our SYN-ACK. */
			if ((flags & TCP_ACK) && seg_ack == sock->snd_nxt) {
				tcp_set_state(sock, TCP_ESTABLISHED);
				NET_DBG("passive open complete :%u <-> %08x:%u\n", sock->local_port,
					net_ntohl(sock->remote_ip), sock->remote_port);
				tcp_unacked_ack(sock, seg_ack, 0, 0, 0);

				/* Handshake complete: hand the child to its listener's
				 * accept callback.  Detach first so the connection stops
				 * counting against the backlog and outlives the
				 * listener.  Save parent: the callback may remove the
				 * listener (or the child) itself. */
				struct tcp_sock *parent = sock->parent;
				if (parent != NULL) {
					/* Passive open: hand the child to its
					 * listener's accept callback.  Detach
					 * first so the connection stops
					 * counting against the backlog and
					 * outlives the listener.  Save parent:
					 * the callback may remove the listener
					 * (or the child) itself. */
					sock->parent = NULL;
					if (parent->accept != NULL) {
						parent->accept(parent->arg, parent, sock);
					} else {
						/* The accept callback was unregistered
						 * mid-handshake: nobody will ever
						 * claim this connection.  Remove the
						 * PCB outright -- the peer's next
						 * segment gets a RST from the demux.
						 * @p sock is not referenced after
						 * this. */
						NET_DBG("syn-rcvd :%u no accept cb, removing "
							"child\n",
							sock->local_port);
						tcp_remove(sock);
					}
				}
				/* parent == NULL: simultaneous open -- the
				 * socket is app-owned and simply stays
				 * ESTABLISHED. */
			} else if (flags & TCP_RST) {
				/* Handshake failed.  A listener's child is
				 * discarded outright (nobody owns it); an
				 * app-owned socket (simultaneous open) is
				 * aborted to CLOSED for the application to
				 * release with tcp_remove(). */
				if (sock->parent != NULL)
					tcp_remove(sock);
				else
					tcp_conn_abort(sock);
			}

			break;

		case TCP_ESTABLISHED: {
			/* Peer aborted the connection: tear it down.  Only a reset
			 * sitting exactly at the receive edge counts (a zero-length
			 * segment is in-window only there, RFC 9293 3.10.7.2). */
			if ((flags & TCP_RST) && seg_seq == sock->rcv_nxt) {
				NET_DBG("established :%u reset by peer, closing\n",
					sock->local_port);
				tcp_conn_abort(sock);
				break;
			}

			/* Send-window bookkeeping first, then ACK processing (the
			 * slide retires acknowledged segments); either reopening the
			 * window or sliding it past queued data is the cue to flush
			 * the unsent queue.  Payload handling (in-order delivery,
			 * out-of-order queueing, re-acks) consumes nb in every
			 * case. */
			uint32_t prev_wnd = sock->snd_wnd;
			bool flush = tcp_window_update(sock, seg_seq, seg_ack, seg_wnd);

			if (flags & TCP_ACK)
				flush |= tcp_unacked_ack(sock, seg_ack, nb->len, flags, prev_wnd);
			if (flush)
				tcp_send_flush_unsent(sock);

			uint16_t plen = nb->len;
			tcp_input_data(sock, seg_seq, nb, flags);

			/* Peer closed its side (passive close): the FIN sits
			 * right behind the payload and consumes one sequence
			 * number.  Acknowledge it and wait for the application
			 * to tcp_close(). */
			if ((flags & TCP_FIN) && seg_seq + plen == sock->rcv_nxt)
				tcp_fin_received(sock);
			return true;
		}

		case TCP_FIN_WAIT_1:
		case TCP_FIN_WAIT_2: {
			if ((flags & TCP_RST) && seg_seq == sock->rcv_nxt) {
				NET_DBG("%s :%u reset by peer, closing\n",
					sock->state == TCP_FIN_WAIT_1 ? "fin-wait-1" : "fin-wait-2",
					sock->local_port);
				tcp_conn_abort(sock);
				break;
			}

			/* Process the peer's ack of our FIN first: when
			 * everything through snd_nxt is acknowledged the
			 * active close advances (FIN_WAIT_1 -> FIN_WAIT_2). */
			uint32_t prev_wnd = sock->snd_wnd;
			bool flush = tcp_window_update(sock, seg_seq, seg_ack, seg_wnd);

			if (flags & TCP_ACK)
				flush |= tcp_unacked_ack(sock, seg_ack, nb->len, flags, prev_wnd);
			if (flush)
				tcp_send_flush_unsent(sock);

			if (sock->state == TCP_FIN_WAIT_1 && sock->snd_una == sock->snd_nxt)
				tcp_set_state(sock, TCP_FIN_WAIT_2);

			/* Our FIN is out, but the peer may keep streaming
			 * until its own FIN (half-close): deliver payload
			 * exactly like ESTABLISHED -- in-order to the recv
			 * callback, out-of-order to the queue, duplicates
			 * re-acked.  Dropping it here would leave the peer
			 * retransmitting into a wall until it gives up. */
			uint16_t plen = nb->len;

			tcp_input_data(sock, seg_seq, nb, flags);

			/* Simultaneous close (FIN_WAIT_1) or the peer's FIN
			 * finally arriving (FIN_WAIT_2): in order, it lands
			 * exactly on the receive edge. */
			if ((flags & TCP_FIN) && seg_seq + plen == sock->rcv_nxt)
				tcp_fin_received(sock);
			/* tcp_input_data() consumed nb on every path. */
			return true;
		}

		case TCP_CLOSING:
			/* Simultaneous close: waiting for the ack of our FIN. */
			if (flags & TCP_ACK) {
				uint32_t prev_wnd = sock->snd_wnd;

				tcp_window_update(sock, seg_seq, seg_ack, seg_wnd);
				if (tcp_unacked_ack(sock, seg_ack, nb->len, flags, prev_wnd) &&
				    sock->snd_una == sock->snd_nxt) {
					tcp_set_state(sock, TCP_TIME_WAIT);
					sock->persist_deadline =
						eas_tick_get() + TCP_TIME_WAIT_TICKS;
					NET_DBG("closing :%u fin acked -> time-wait\n",
						sock->local_port);
				}
			}
			break;

		case TCP_LAST_ACK:
			if ((flags & TCP_ACK) && seg_ack == sock->snd_nxt) {
				NET_DBG("last-ack :%u fin acked -> closed\n", sock->local_port);
				tcp_set_state(sock, TCP_CLOSED);
				sock->flags &= ~TCP_FLAGS_CONNECTED;
			}
			break;

		case TCP_CLOSE_WAIT:
			/* Peer retransmitting its FIN (our ack was lost):
			 * re-acknowledge the current edge. */
			if (flags & TCP_FIN)
				tcp_send_untracked_ctl(sock->local_ip, sock->local_port,
						       sock->remote_ip, sock->remote_port, TCP_ACK,
						       sock->snd_nxt, sock->rcv_nxt,
						       tcp_window_advertise(sock), NULL);
			break;

		case TCP_TIME_WAIT:
			/* Peer retransmitting its FIN (our final ack was
			 * lost): re-acknowledge, stay in TIME_WAIT. */
			if ((flags & TCP_FIN) && seg_seq + (nb->len) == sock->rcv_nxt - 1u) {
				NET_DBG("time-wait :%u fin re-acked\n", sock->local_port);
				tcp_send_untracked_ctl(sock->local_ip, sock->local_port,
						       sock->remote_ip, sock->remote_port, TCP_ACK,
						       sock->snd_nxt, sock->rcv_nxt,
						       tcp_window_advertise(sock), NULL);
			}
			break;

		default:
			break;
	}

	return false;
}

/* ---- Input entry point -------------------------------------------------- */

void tcp_input(struct nbuf *nb, struct net_if *iface, uint32_t src_ip, uint32_t dst_ip)
{
	if (nb == NULL || iface == NULL) {
		nbuf_free(nb);
		return;
	}

	if (nb->len < TCP_HDR_LEN) {
		nbuf_free(nb);
		return;
	}

	struct tcp_hdr *tcp = nbuf_data(nb, 0);
	if (tcp == NULL) {
		nbuf_free(nb);
		return;
	}

	uint16_t src_port = net_ntohs(tcp->src_port);
	uint16_t dst_port = net_ntohs(tcp->dst_port);
	uint8_t flags = tcp->flags;
	uint32_t seg_seq = net_ntohl(tcp->seq);
	uint32_t seg_ack = net_ntohl(tcp->ack);
	uint32_t seg_wnd = net_ntohs(tcp->window);

	/* Header length (in bytes) from the data-off field. */
	uint16_t hdr_len = (uint16_t)((tcp->data_off >> 4) * 4u);
	if (hdr_len < TCP_HDR_LEN || hdr_len > nb->len) {
		nbuf_free(nb);
		return;
	}

	uint16_t seg_len = (uint16_t)(nb->len - hdr_len);
	if (flags & (TCP_SYN | TCP_FIN))
		seg_len++; /* SYN/FIN consume one sequence number */

	NET_DBG("rx %08x:%u -> %08x:%u fl=%02x seq=%u ack=%u len=%u wnd=%u\n", net_ntohl(src_ip),
		src_port, net_ntohl(dst_ip), dst_port, flags, seg_seq, seg_ack, seg_len, seg_wnd);

	/* Verify checksum. */
	if (net_chksum_tcp(nb, src_ip, dst_ip, (uint16_t)nb->len) != 0) {
		nbuf_free(nb);
		return;
	}

	/* Peer's MSS option (SYN/SYN-ACK only; 0 when absent). */
	uint16_t seg_mss = (flags & TCP_SYN) ? tcp_parse_mss(tcp, hdr_len) : 0;

	nbuf_pull(nb, hdr_len);

	/* Find a matching socket.  Prefer a full 4-tuple match: an
	 * existing connection or a handshake in progress, handled by
	 * the state machine.  Otherwise fall back to a LISTEN socket
	 * on the destination port: a new connection request, handled
	 * by the listener path. */
	struct tcp_sock *match = NULL;
	struct tcp_sock *wild = NULL;
	struct tcp_sock *it;
	dlist_for_each_entry(&tcp_socks, it, struct tcp_sock, list_node) {
		if (it->local_port != dst_port)
			continue;
		if (it->local_ip != 0 && it->local_ip != dst_ip)
			continue;
		if (it->remote_port == src_port && it->remote_ip == src_ip) {
			match = it;
			break;
		}
		if (wild == NULL && it->state == TCP_LISTEN)
			wild = it;
	}

	if (match != NULL) {
		if (!tcp_handle_state(match, flags, seg_seq, seg_ack, seg_wnd, seg_mss, nb))
			nbuf_free(nb);
	} else if (wild != NULL) {
		if (!(flags & TCP_SYN)) {
			/* The listener does not want this segment: refuse it
			 * (RFC 9293 3.10.7.1).  Consumes nb. */
			tcp_reply_rst(nb, src_ip, dst_ip, src_port, dst_port, flags, seg_seq,
				      seg_ack, seg_len);
		} else {
			tcp_handle_listen(wild, src_ip, src_port, seg_seq, seg_wnd, seg_mss);
			nbuf_free(nb);
		}
	} else {
		/* No socket wants this segment: reply RST unless it is
		 * itself a RST or a broadcast/multicast frame.  Consumes
		 * nb. */
		NET_DBG("demux: no match for %08x:%u -> %08x:%u\n", net_ntohl(src_ip), src_port,
			net_ntohl(dst_ip), dst_port);
		tcp_reply_rst(nb, src_ip, dst_ip, src_port, dst_port, flags, seg_seq, seg_ack,
			      seg_len);
	}
}
