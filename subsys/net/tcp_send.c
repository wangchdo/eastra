/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP segment output
 *
 * Builds and transmits every outgoing segment: control segments
 * (SYN / SYN-ACK / pure ACKs / RST) and the data-send path.  Segments
 * that need reliability are tracked on the socket's unacked list with
 * a retransmit deadline; the timer itself lives in tcp.c.
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>

#include <eas/net/checksum.h>
#include <eas/net/err.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>
#include <eas/net/tcp.h>

#include "tcp.h"
#include "debug.h"

/* Build the TCP header around the payload already in @p nb and hand
 * the frame to IPv4.  The endpoints are explicit -- the RST-reply
 * path has no socket at all, it answers from the reversed incoming
 * 4-tuple.  @p opt_mss > 0 appends an MSS option (SYN/SYN-ACK).
 * When @p seg is given, record the egress interface and header
 * position for later retransmits. */
static net_err_t tcp_send_payload(struct nbuf *nb, uint8_t flags, uint32_t seq, uint32_t ack,
				  uint16_t wnd, uint32_t src_ip, uint16_t src_port, uint32_t dst_ip,
				  uint16_t dst_port, uint16_t opt_mss, struct tcp_seg *seg)
{
	if (nb == NULL)
		return NET_ERR_ARG;

	uint16_t opt_len = (opt_mss != 0) ? 4u : 0u;
	struct tcp_hdr *tcp = nbuf_push(nb, TCP_HDR_LEN + opt_len);
	if (tcp == NULL) {
		return NET_ERR_BUF;
	}

	tcp->src_port = net_htons(src_port);
	tcp->dst_port = net_htons(dst_port);
	tcp->seq = net_htonl(seq);
	tcp->ack = net_htonl(ack);
	tcp->data_off = (uint8_t)(((TCP_HDR_LEN + opt_len) / 4u) << 4);
	tcp->flags = flags;
	tcp->window = net_htons(wnd);
	tcp->chksum = 0;
	tcp->urg_ptr = 0;

	if (opt_len != 0) {
		/* MSS option (kind 2, len 4). */
		uint8_t *opts = (uint8_t *)tcp + TCP_HDR_LEN;
		opts[0] = 2u;
		opts[1] = 4u;
		opts[2] = (uint8_t)(opt_mss >> 8);
		opts[3] = (uint8_t)(opt_mss & 0xFFu);
	}

	/* Route once: we need the source IP for the TCP checksum, the
	 * egress interface for later retransmits (seg->iface -- rtx
	 * silently no-ops without it), and the same interface is passed
	 * to ipv4_output to avoid a second route lookup. */
	/* Error contract: on failure the buffer comes back exactly as
	 * received -- the header pushed below is unpushed.  Callers
	 * re-queue failed unsent segments, and a header left in the
	 * nbuf would be pushed a second time into a corrupt nested
	 * frame on the retry. */
	struct net_if *iface = ipv4_route(dst_ip);
	if (iface == NULL) {
		nbuf_pull(nb, TCP_HDR_LEN + opt_len);
		return NET_ERR_RTE;
	}

	if (src_ip == 0)
		src_ip = iface->ip_addr;

	if (seg != NULL) {
		seg->iface = iface;
		seg->tcp = tcp;
	}

	tcp->chksum = net_chksum_tcp(nb, src_ip, dst_ip, (uint16_t)nb->len);

	net_err_t err = ipv4_output(nb, src_ip, dst_ip, IPv4_PROTO_TCP, 0, 0, iface);

	if (err != NET_ERR_OK) {
		nbuf_pull(nb, TCP_HDR_LEN + opt_len);
		if (seg != NULL)
			seg->tcp = NULL; /* the header went back into headroom */
	}
	return err;
}

/* Active open: send the SYN (with our MSS) and move to SYN_SENT. */
net_err_t tcp_send_con_sync(struct tcp_sock *sock)
{
	NET_DBG("active open :%u -> %08x:%u syn seq=%u\n", sock->local_port,
		net_ntohl(sock->remote_ip), sock->remote_port, sock->snd_una);
	net_err_t ret = tcp_send_tracked_ctl(sock, TCP_SYN, sock->snd_una, 0, CONFIG_TCP_MSS);
	if (ret == NET_ERR_OK) {
		tcp_set_state(sock, TCP_SYN_SENT);
		sock->flags |= TCP_FLAGS_CONNECTED;
	}

	return ret;
}

/* Send a control segment that needs no retransmission tracking
 * (pure ACKs, RST).  Endpoints are explicit, so callers need no
 * socket.  @p wnd is the advertised receive window (0 on a RST).
 * @p nb may be NULL to allocate an empty buffer; otherwise the
 * buffer is reused in place (it must carry TCP_HDR_LEN of headroom;
 * any payload in it becomes part of the segment) and is consumed on
 * success and failure alike. */
net_err_t tcp_send_untracked_ctl(uint32_t src_ip, uint16_t src_port, uint32_t dst_ip,
				 uint16_t dst_port, uint8_t flags, uint32_t seq, uint32_t ack,
				 uint16_t wnd, struct nbuf *nb)
{
	if (nb == NULL) {
		nb = nbuf_alloc(NET_NBUF_HEADROOM, 0);
		if (nb == NULL)
			return NET_ERR_MEM;
	}
	net_err_t ret = tcp_send_payload(nb, flags, seq, ack, wnd, src_ip, src_port, dst_ip,
					 dst_port, 0, NULL);
	if (ret != NET_ERR_OK)
		nbuf_free(nb);
	return ret;
}

/* Send a control segment tracked for retransmission (SYN, SYN-ACK,
 * later FIN). */
net_err_t tcp_send_tracked_ctl(struct tcp_sock *sock, uint8_t flags, uint32_t seq, uint32_t ack,
			       uint16_t opt_mss)
{
	struct tcp_seg *seg = tcp_seg_alloc();
	if (seg == NULL)
		return NET_ERR_MEM;

	/* SYN and FIN each consume one sequence number. */
	seg->len = (flags & (TCP_SYN | TCP_FIN)) ? 1u : 0u;

	seg->nb = nbuf_alloc(NET_NBUF_HEADROOM, 0);
	if (seg->nb == NULL) {
		tcp_seg_free(seg);
		return NET_ERR_MEM;
	}

	/* seg holds one reference; the TX path consumes another. */
	nbuf_ref(seg->nb);
	net_err_t ret = tcp_send_payload(seg->nb, flags, seq, ack, tcp_window_advertise(sock),
					 sock->local_ip, sock->local_port, sock->remote_ip,
					 sock->remote_port, opt_mss, seg);

	if (ret != NET_ERR_OK) {
		/* The TX path returns our reference unconsumed on error, so
		 * drop it here; tcp_seg_free() drops seg's own reference. */
		nbuf_free(seg->nb);
		tcp_seg_free(seg);
	} else {
		bool is_syn = (flags & TCP_SYN);
		tcp_unacked_append(sock, seg, is_syn);
	}

	return ret;
}

/* Split the tail off an unsent segment so the head fits the peer's
 * remaining window: @p keep bytes stay in @p seg, the rest moves to
 * a fresh segment which the caller queues right after it.  Returns
 * NULL (with @p seg untouched) when memory runs out. */
static struct tcp_seg *seg_split_tail(struct tcp_seg *seg, uint16_t keep)
{
	uint16_t rest = seg->len - keep;

	struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, rest);
	if (nb == NULL)
		return NULL;
	void *dst = nbuf_put(nb, rest);
	if (dst == NULL) {
		nbuf_free(nb);
		return NULL;
	}
	memcpy(dst, nbuf_data(seg->nb, keep), rest);

	struct tcp_seg *tail = tcp_seg_alloc();
	if (tail == NULL) {
		nbuf_free(nb);
		return NULL;
	}
	tail->nb = nb;
	tail->len = rest;
	seg->len = keep;
	seg->nb->len = keep;     /* unsent nbufs carry pure payload */
	seg->nb->tot_len = keep; /* single node: keep the chain invariant */
	return tail;
}

/* Caller must hold net_lock.  Transmit queued unsent segments while
 * the peer's advertised window admits them.  Segments are sent whole
 * (splitting to fit a partly-opened window first); with the window
 * closed and data still queued, the persist probe is armed. */
void tcp_send_flush_unsent(struct tcp_sock *sock)
{
	while (!dlist_is_empty(&sock->unsent)) {
		uint32_t flight = sock->snd_nxt - sock->snd_una;
		if (flight >= sock->snd_wnd)
			break; /* window closed or full: persist probe takes over */

		struct tcp_seg *seg = dlist_entry(sock->unsent.head.next, struct tcp_seg, node);
		uint32_t avail = sock->snd_wnd - flight;

		if (seg->len > avail) {
			/* Partly-opened window: send what fits, keep the tail
			 * queued. */
			struct tcp_seg *tail = seg_split_tail(seg, (uint16_t)avail);
			if (tail == NULL)
				break; /* out of memory: retry on the next flush */
			dlist_insert_after(&seg->node, &tail->node);
			NET_DBG("flow :%u split %u/%u (wnd %u)\n", sock->local_port,
				(unsigned)avail, (unsigned)(avail + tail->len), sock->snd_wnd);
		}

		dlist_remove(&seg->node);
		/* seg holds one reference; the TX path consumes another. */
		nbuf_ref(seg->nb);
		NET_DBG("send :%u %u bytes seq=%u ack=%u\n", sock->local_port, seg->len,
			sock->snd_nxt, sock->rcv_nxt);
		net_err_t err = tcp_send_payload(seg->nb, seg->flags, sock->snd_nxt, sock->rcv_nxt,
						 tcp_window_advertise(sock), sock->local_ip,
						 sock->local_port, sock->remote_ip,
						 sock->remote_port, 0, seg);
		if (err != NET_ERR_OK) {
			/* Transient (route/interface): the TX path did not
			 * consume our extra reference, so drop it before the
			 * segment goes back on the queue for the next
			 * ack-driven flush. */
			nbuf_free(seg->nb);
			dlist_prepend(&sock->unsent, &seg->node);
			break;
		}
		tcp_unacked_append(sock, seg, false);

		/* A queued FIN just went on the wire: the closing state
		 * machine advances only now -- never while the FIN is still
		 * waiting behind unsent data. */
		if (seg->flags & TCP_FIN) {
			sock->flags &= ~TCP_FLAGS_CLOSING;
			if (sock->state == TCP_ESTABLISHED) {
				tcp_set_state(sock, TCP_FIN_WAIT_1);
				NET_DBG("close :%u -> fin-wait-1\n", sock->local_port);
			} else if (sock->state == TCP_CLOSE_WAIT) {
				tcp_set_state(sock, TCP_LAST_ACK);
				NET_DBG("close :%u -> last-ack\n", sock->local_port);
			}
		}
	}

	/* Data still queued with nothing going out: schedule persist
	 * probes (deadline is only meaningful while unsent is
	 * non-empty). */
	if (!dlist_is_empty(&sock->unsent))
		sock->persist_deadline = eas_tick_get() + TCP_PERSIST_RTO_TICKS;
}

/* Zero-window probe: one byte from the head unsent segment, sent
 * untracked.  A peer with a closed window discards the byte but must
 * answer with a fresh ACK carrying its window; the real segment is
 * transmitted unchanged once the window reopens. */
void tcp_send_persist_probe(struct tcp_sock *sock)
{
	struct tcp_seg *seg = dlist_entry(sock->unsent.head.next, struct tcp_seg, node);
	if (seg->nb == NULL || seg->len == 0)
		return;

	struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, 1);
	if (nb == NULL)
		return;
	void *p = nbuf_put(nb, 1);
	if (p == NULL) {
		nbuf_free(nb);
		return;
	}
	memcpy(p, nbuf_data(seg->nb, 0), 1);

	NET_DBG("persist :%u probe seq=%u (%u bytes queued)\n", sock->local_port, sock->snd_nxt,
		(unsigned)(seg->len));
	net_err_t err = tcp_send_payload(
		nb, TCP_ACK, sock->snd_nxt, sock->rcv_nxt, tcp_window_advertise(sock),
		sock->local_ip, sock->local_port, sock->remote_ip, sock->remote_port, 0, NULL);
	if (err != NET_ERR_OK)
		nbuf_free(nb);
}

/* Send @p data on an established connection.  Splits it into
 * MSS-sized segments and queues them; only what the peer's
 * advertised window (SND.WND) admits goes on the wire immediately --
 * the rest drains from the unsent queue as acks slide snd_una and
 * the peer opens the window. */
net_err_t tcp_send(struct tcp_sock *sock, const void *data, uint16_t len)
{
	if (sock == NULL || data == NULL)
		return NET_ERR_ARG;
	/* Half-close: after the peer's FIN (CLOSE_WAIT) we may still
	 * send.  A close() with its FIN still queued refuses further
	 * data -- bytes behind a FIN can never be delivered. */
	if (sock->state != TCP_ESTABLISHED && sock->state != TCP_CLOSE_WAIT)
		return NET_ERR_CONN;
	if (sock->flags & TCP_FLAGS_CLOSING)
		return NET_ERR_CONN;
	if (len == 0)
		return NET_ERR_OK;

	const uint8_t *pos = data;
	uint16_t left = len;

	net_lock();
	while (left > 0) {
		uint16_t chunk = left > sock->snd_mss ? sock->snd_mss : left;

		/* Payload first; tcp_send_payload pushes the header. */
		struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, chunk);
		if (nb == NULL) {
			net_unlock();
			return NET_ERR_MEM;
		}

		void *payload = nbuf_put(nb, chunk);
		if (payload == NULL) {
			nbuf_free(nb);
			net_unlock();
			return NET_ERR_BUF;
		}
		memcpy(payload, pos, chunk);

		struct tcp_seg *seg = tcp_seg_alloc();
		if (seg == NULL) {
			nbuf_free(nb);
			net_unlock();
			return NET_ERR_MEM;
		}
		seg->nb = nb;
		seg->len = chunk;
		seg->flags = TCP_ACK | TCP_PSH;
		dlist_append(&sock->unsent, &seg->node);

		pos += chunk;
		left -= chunk;
	}

	/* Transmit whatever fits the window now; the ack stream flushes
	 * the rest. */
	tcp_send_flush_unsent(sock);
	net_unlock();
	return NET_ERR_OK;
}
