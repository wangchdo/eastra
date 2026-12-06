/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.  The TCP
 * layer is split into tcp.c (sockets, segment pools), tcp_timer.c
 * (retransmit timing, RTT estimation), tcp_recv.c (segment input),
 * tcp_send.c (segment output) and tcp_window.c (window bookkeeping).
 */

#ifndef TCP_INTERNAL_H
#define TCP_INTERNAL_H

#include <stdint.h>

#include <eas/clock.h>
#include <eas/dlist.h>
#include <eas/net/err.h>
#include <eas/net/tcp.h>
#include <eas/net/nbuf.h>

/* One tracked outbound segment (retransmission bookkeeping).  Not
 * part of the public API: applications only see tcp_sock and the
 * send/recv callbacks. */
struct tcp_seg {
	struct dlist_node node;
	struct net_if *iface;
	struct tcp_hdr *tcp;
	struct nbuf *nb;
	uint32_t len;            /**< Sequence-space length (incl. SYN/FIN).  */
	eas_tick_t rtx_deadline; /**< Tick at which the next retransmit fires. */
	uint8_t rtx_retries;     /**< Retransmit attempts so far.             */
	eas_tick_t first_tx;     /**< First-transmission tick (Karn's rule).  */
	uint8_t flags;           /**< Segment TCP flags (ACK/PSH/FIN).        */
};

/* One buffered out-of-order receive entry: payload ahead of rcv_nxt,
 * held until the gap fills.  Allocated from the static ooo pool
 * (tcp.c), sized by CONFIG_TCP_OOO_QUEUE. */
struct tcp_ooo_entry {
	struct dlist_node node;
	struct nbuf *nb; /**< Payload (header stripped).             */
	uint32_t seq;    /**< Segment sequence number.               */
	uint16_t len;    /**< Payload bytes.                         */
	uint8_t flags;   /**< Segment flags (TCP_FIN may ride along). */
};

void tcp_input(struct nbuf *nb, struct net_if *iface, uint32_t src_ip, uint32_t dst_ip);

/* Set the connection state, firing the registered state callback
 * (socket.c's blocking close sleeps on it).  Caller must hold
 * net_lock; tcp_new() initializes the state directly instead (no
 * callback exists yet, and no transition happened). */
void tcp_set_state(struct tcp_sock *sock, enum tcp_state state);

bool tcp_port_in_use(uint16_t port, uint32_t ip);

void tcp_tmr(void);

/* ---- Shared configuration --------------------------------------------- */

/* Retransmission timing, shared by the timer (tcp_timer.c) and the
 * send path that stamps deadlines (tcp_send.c). */
#define TCP_SYN_RTO_TICKS    EAS_MS_TO_TICKS(CONFIG_TCP_SYN_RTO_MS)
#define TCP_SYN_MAX_RETRIES  CONFIG_TCP_SYN_RETRIES
#define TCP_DATA_RTO_TICKS   EAS_MS_TO_TICKS(CONFIG_TCP_DATA_RTO_MS)
#define TCP_DATA_MAX_RETRIES CONFIG_TCP_DATA_RETRIES

/* Ceiling for the estimated data RTO (RTT estimation can only raise
 * it up to here). */
#define TCP_RTO_MAX_TICKS (30u * EAS_TICKS_PER_SEC)

/* Zero-window persist probe cadence. */
#define TCP_PERSIST_RTO_TICKS EAS_MS_TO_TICKS(1000)

/* TIME_WAIT duration after the final ACK of a close. */
#define TCP_TIME_WAIT_TICKS EAS_MS_TO_TICKS(CONFIG_TCP_TIME_WAIT_MS)

/* ---- Sequence-number ordering (RFC 9293) ------------------------------- */

#define TCP_SEQ_LT(a, b)  ((int32_t)((uint32_t)(a) - (uint32_t)(b)) < 0)
#define TCP_SEQ_LEQ(a, b) ((int32_t)((uint32_t)(a) - (uint32_t)(b)) <= 0)

/* ---- tcp.c: sockets and pools ------------------------------------------ */

/* Global TCP socket list (demux and backlog walk it). */
extern struct dlist tcp_socks;

uint32_t tcp_new_iss(uint32_t local, uint32_t remote);
struct tcp_seg *tcp_seg_alloc(void);

/* Allocate/free one out-of-order receive entry from the static ooo
 * pool (NULL when the pool -- and with it the receive queue -- is
 * full). */
struct tcp_ooo_entry *tcp_ooo_alloc(void);
void tcp_ooo_free(struct tcp_ooo_entry *e);

/* Drops any list membership together with the segment's nbuf
 * reference. */
void tcp_seg_free(struct tcp_seg *seg);

/* ---- tcp_timer.c: retransmission timing -------------------------------- */

/* Retransmit one tracked segment immediately (bumps the retry
 * counter, re-arms the deadline with backoff, re-sorts the unacked
 * list).  Used by the timer and by fast retransmit. */
void tcp_seg_retransmit(struct tcp_sock *sock, struct tcp_seg *seg, eas_tick_t now);

/* Free every buffered out-of-order segment (socket teardown).
 * Implemented in tcp_recv.c, which owns the receive queue. */
void tcp_ooo_flush(struct tcp_sock *sock);

/* Tear a connection down after an error (peer reset, retransmit
 * failure): flush the tracked and queued segments, clear connection
 * state and park the socket in CLOSED.  The PCB stays alive for its
 * owner to release with tcp_remove(). */
void tcp_conn_abort(struct tcp_sock *sock);

/* RFC 6298 RTT estimation: fold @p rtt (a sample in ticks from a
 * segment acked on its first transmission) into srtt/rttvar and
 * update the data RTO.  Implemented in tcp_timer.c, next to the
 * backoff and RTO selection it feeds. */
void tcp_rtt_update(struct tcp_sock *sock, eas_tick_t rtt);

/* ---- tcp_send.c: segment output ---------------------------------------- */

/* Transmit queued unsent segments while the peer's advertised window
 * admits them (called from the input path when an ack slides snd_una
 * or the peer opens the window).  Data that does not fit waits on
 * the unsent queue; with the window closed, the persist probe
 * cadence is armed. */
void tcp_send_flush_unsent(struct tcp_sock *sock);

/* Zero-window probe: one untracked byte from the head of the unsent
 * queue, forcing the peer to answer with a fresh window. */
void tcp_send_persist_probe(struct tcp_sock *sock);

/* Active open: send the SYN and move to SYN_SENT. */
net_err_t tcp_send_con_sync(struct tcp_sock *sock);

/* Send a control segment that needs no retransmission tracking
 * (pure ACKs, RST).  Endpoints are explicit, so callers need no
 * socket (the RST reply answers from the reversed incoming
 * 4-tuple).  @p wnd is the advertised receive window (0 on a RST).
 * @p nb may be NULL to allocate an empty buffer; otherwise the
 * buffer is reused in place and consumed either way. */
net_err_t tcp_send_untracked_ctl(uint32_t src_ip, uint16_t src_port, uint32_t dst_ip,
				 uint16_t dst_port, uint8_t flags, uint32_t seq, uint32_t ack,
				 uint16_t wnd, struct nbuf *nb);

/* Send a control segment tracked for retransmission (SYN, SYN-ACK,
 * later FIN).  @p opt_mss > 0 appends an MSS option (SYN/SYN-ACK). */
net_err_t tcp_send_tracked_ctl(struct tcp_sock *sock, uint8_t flags, uint32_t seq, uint32_t ack,
			       uint16_t opt_mss);

/* ---- tcp_window.c: window bookkeeping ---------------------------------- */
/* Pure state operations (no segment I/O): they own the sequence and
 * window members of tcp_sock (snd_una/snd_nxt/snd_wnd/snd_wl1/snd_wl2
 * via every write; rcv_nxt's established-path advances live in
 * tcp_recv.c's delivery).  Callers react to the returned events. */

/* Open the send window at an ISN (active open, listener fork); also
 * initializes the segment queues. */
void tcp_window_init(struct tcp_sock *sock, uint32_t isn);

/* Seed the window state from a handshake segment (SYN or SYN-ACK).
 * @p seg_mss is the peer's MSS option (0 if absent). */
void tcp_window_seed(struct tcp_sock *sock, uint32_t seg_seq, uint32_t seg_ack, uint32_t seg_wnd,
		     uint16_t seg_mss);

/* Advertised receive window for @p sock, host byte order. */
uint16_t tcp_window_advertise(const struct tcp_sock *sock);

/* Record the window advertised by an incoming segment (RFC 9293
 * SND.WND update, guarded by snd_wl1/snd_wl2 against old segments).
 * Returns true when the window changed -- grew, in particular. */
bool tcp_window_update(struct tcp_sock *sock, uint32_t seg_seq, uint32_t seg_ack, uint32_t seg_wnd);

/* Slide the send window on an ACK: retire fully-acknowledged segments
 * from the unacked list and advance snd_una.  ACKs outside
 * [snd_una, snd_nxt] are ignored; duplicate acks drive fast
 * retransmit.  @p seg_plen/@p seg_flags describe the segment that
 * carried the ack and @p prev_wnd is the window recorded before that
 * segment was applied -- together they decide whether it counts as a
 * bare duplicate ack (the fast-retransmit trigger).  Returns true
 * when the ack was accepted (snd_una advanced). */
bool tcp_unacked_ack(struct tcp_sock *sock, uint32_t ack_no, uint16_t seg_plen, uint8_t seg_flags,
		     uint32_t prev_wnd);

void tcp_unacked_append(struct tcp_sock *sock, struct tcp_seg *seg, bool is_syn);

#endif /* TCP_INTERNAL_H */
