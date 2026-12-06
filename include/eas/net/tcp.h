/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TCP (Transmission Control Protocol) layer
 *
 * Provides a callback-based raw API mirroring the UDP layer: each TCP
 * socket (protocol control block) is bound to a local port and an
 * optional remote endpoint; incoming segments are demultiplexed by the
 * 4-tuple and dispatched to a registered @c recv callback.
 *
 * This header currently exposes the socket lifecycle, the receive
 * callback and the data-send path.  The handshake, per-segment
 * retransmission, flow control and reset handling are in; the FIN
 * state machine and congestion control are added in subsequent
 * steps.
 *
 * @note Locking: every TCP API serializes internally against the
 * net thread with the core net lock (recursive) -- callers never
 * need to lock, and calling back into the stack from the accept or
 * recv callbacks is safe.  Those callbacks run in net-thread
 * context with the lock held: they must not block for long.
 */

#ifndef NET_TCP_H
#define NET_TCP_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/dlist.h>
#include <eas/net/err.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nbuf;
struct net_if;
struct tcp_sock;

/** TCP socket states (RFC 9293). */
enum tcp_state {
	TCP_CLOSED = 0,
	TCP_LISTEN,
	TCP_SYN_SENT,
	TCP_SYN_RCVD,
	TCP_ESTABLISHED,
	TCP_FIN_WAIT_1,
	TCP_FIN_WAIT_2,
	TCP_CLOSE_WAIT,
	TCP_CLOSING,
	TCP_LAST_ACK,
	TCP_TIME_WAIT,
};

/** TCP socket flags. */
#define TCP_FLAGS_CONNECTED 0x01u
#define TCP_FLAGS_CLOSING   0x02u /* close() issued; FIN not on wire yet */

#include <eas/clock.h>

/**
 * @brief Receive callback invoked when a segment arrives for @p sock.
 *
 * The return value gates the acknowledgement: data is never acked
 * before its owner holds it.  Accepting consumes @p nb; refusing
 * leaves @p nb untouched and the peer retransmits -- the
 * flow-control backstop when a receive queue is full.
 *
 * @param arg       User argument set via @c tcp_recv().
 * @param sock      The socket that received the segment.
 * @param nb        Segment payload (TCP header already stripped).
 * @param src_ip    Source IPv4 (network byte order).
 * @param src_port  Source port (host byte order).
 *
 * @return true when accepted (the callback owns @p nb and must free
 *         it); false when refused (@p nb is left untouched).
 */
typedef bool (*tcp_recv_fn)(void *arg, struct tcp_sock *sock, struct nbuf *nb, uint32_t src_ip,
			    uint16_t src_port);

/**
 * @brief Accept callback invoked when a listener's child completes
 * its handshake.
 *
 * Runs in net-thread context (under the core net lock).  @p newsock
 * is already detached from @p listener: it no longer counts against
 * the listen backlog and outlives the listener.  The callback takes
 * ownership of @p newsock and eventually releases it with
 * tcp_remove().
 */
typedef void (*tcp_accept_fn)(void *arg, struct tcp_sock *listener, struct tcp_sock *newsock);

/**
 * Connection-state-change callback.
 *
 * Invoked under net_lock on every state transition (see
 * tcp_state_cb()); the argument is the socket's shared callback
 * argument (sock->arg).  Runs in net-thread context for RX/timer
 * driven transitions and in the calling thread's context for
 * API-driven ones (listen/connect/close).
 */
typedef void (*tcp_state_fn)(void *arg, struct tcp_sock *sock);

/* Members are grouped by alignment width (pointers/lists first, then
 * 4-, 2- and 1-byte scalars) so the ABI inserts no interior padding,
 * and by function within each group. */

struct tcp_sock {
	/* Global TCP socket list linkage. */
	struct dlist_node list_node;

	/* One shared callback argument per socket: accept and recv are
	 * never live on the same socket (accept fires on listeners,
	 * recv on connections), and children inherit the listener's
	 * recv/arg at fork time.  The accept callback may overwrite
	 * newsock->arg when taking ownership of a connection. */
	tcp_accept_fn accept;  /**< Child-established callback (listeners) */
	tcp_recv_fn recv;      /**< Receive callback.                      */
	tcp_state_fn state_cb; /**< State-transition callback (optional). */
	void *arg;             /**< Callback argument (shared).            */

	struct tcp_sock *parent; /**< Listener this child was forked from */

	/* Segment queues (each a dlist). */
	struct dlist unsent;  /**< Segments queued for sending.         */
	struct dlist unacked; /**< Segments sent but not yet acked.     */
	struct dlist ooo;     /**< Out-of-order receive queue.          */

	/* Endpoint identity (host byte order). */
	uint32_t local_ip;    /**< Bound local IP (0 = any).            */
	uint32_t remote_ip;   /**< Connected remote IP (0 = none).      */
	uint16_t local_port;  /**< Bound local port.                    */
	uint16_t remote_port; /**< Connected remote port.               */

	/* Send / receive sequence numbers (host byte order).  Filled in
	 * during the handshake; meaningful once state >= SYN_RCVD. */
	uint32_t snd_una; /**< Oldest unacknowledged byte.          */
	uint32_t snd_nxt; /**< Next byte to send.                   */
	uint32_t rcv_nxt; /**< Next byte expected from peer.        */

	/* Peer's advertised window and the SND.WL1/SND.WL2 bookkeeping
	 * that guards it against updates from old reordered segments
	 * (RFC 9293).  Managed by tcp_window.c. */
	uint32_t snd_wnd; /**< Peer's receive window (SND.WND).     */
	uint32_t snd_wl1; /**< Seq of the last window-setting seg.  */
	uint32_t snd_wl2; /**< Ack of the last window-setting seg.  */

	/* Retransmission timing (ticks).  persist_deadline is meaningful
	 * while payload waits in the unsent queue (zero-window persist
	 * probes, so a lost window update cannot deadlock the
	 * connection).  srtt/rttvar/rto implement RFC 6298 for data
	 * segments (the SYN keeps a fixed RTO); samples come from
	 * segments acked on their first transmission only (Karn's
	 * algorithm). */
	eas_tick_t persist_deadline;
	eas_tick_t srtt;   /**< Smoothed round-trip time.            */
	eas_tick_t rttvar; /**< Round-trip-time variation.           */
	eas_tick_t rto;    /**< Current data retransmit timeout.     */

	/* Small scalars. */
	uint16_t snd_mss; /**< Peer's receive MSS (per-segment limit). */
	uint8_t state;    /**< enum tcp_state.                         */
	uint8_t flags;    /**< TCP_FLAGS_*.                            */
	uint8_t dup_acks; /**< Consecutive duplicate acks.             */
	bool rtt_valid;   /**< srtt/rttvar initialized?                */
	bool rcv_stalled; /**< Last delivery refused: advertise 0 until
			       a retry lands (bounds the retransmit
			       storm while the app drains its queue). */
};

/**
 * @brief Initialize the TCP subsystem.
 */
void tcp_init(void);

/**
 * @brief Allocate a new TCP socket.
 *
 * @return Pointer on success, NULL on failure.
 */
struct tcp_sock *tcp_new(void);

/**
 * @brief Free a TCP socket (removes it from the global list).
 *
 * Safe to call from within accept/recv callbacks: afterwards the
 * stack no longer touches the socket, but the callback itself must
 * not use the socket pointer either.
 */
void tcp_remove(struct tcp_sock *sock);

/**
 * @brief Bind a socket to a local IP and port.
 *
 * @param sock  socket to bind.
 * @param ip   Local IP (0 = any).
 * @param port Local port (host byte order, 0 = auto-assign ephemeral).
 * @return NET_ERR_OK or NET_ERR_USE if port is taken.
 */
net_err_t tcp_bind(struct tcp_sock *sock, uint32_t ip, uint16_t port);

/**
 * @brief Bind a socket to a local IP and port and place it in LISTEN.
 *
 * Equivalent to @c tcp_bind followed by a transition to the LISTEN
 * state, after which incoming SYNs for the local port trigger the
 * passive-open handshake.
 *
 * @param sock  socket to bind.
 * @param ip   Local IP (0 = any).
 * @param port Local port (host byte order).
 * @return NET_ERR_OK or NET_ERR_USE if port is taken.
 */
net_err_t tcp_listen(struct tcp_sock *sock, uint32_t ip, uint16_t port);

/**
 * @brief Register the accept callback on a listening socket.
 *
 * The callback runs when a child forked by @p sock completes its
 * passive handshake.  The child is detached from @p listener before
 * the call (it stops counting against the listen backlog,
 * CONFIG_TCP_BACKLOG, and outlives the listener).  Children are
 * handed over in net-thread context, i.e. from the same thread that
 * drives the recv callbacks.
 *
 * @param sock   Listening socket.
 * @param accept Callback, or NULL to unregister.
 * @param arg    Opaque argument passed to the callback.
 */
void tcp_accept(struct tcp_sock *sock, tcp_accept_fn accept, void *arg);

/**
 * @brief Connect a socket to a remote IP and port.
 *
 * @param sock  socket to connect.
 * @param ip   Remote IP (network byte order).
 * @param port Remote port (host byte order).
 * @return NET_ERR_OK on success.
 */
net_err_t tcp_connect(struct tcp_sock *sock, uint32_t ip, uint16_t port);

/**
 * @brief Disconnect a socket (clears the remote endpoint).
 */
void tcp_disconnect(struct tcp_sock *sock);

/**
 * @brief Set the receive callback.
 */
void tcp_recv(struct tcp_sock *sock, tcp_recv_fn recv, void *arg);

/**
 * @brief Set the state-change callback.
 *
 * The callback receives the socket's shared callback argument
 * (sock->arg, set through tcp_recv()/tcp_accept()) and fires under
 * net_lock on every state transition.  Use it to wake threads
 * blocked on connection progress (e.g. a blocking close) instead
 * of polling.
 *
 * @param sock socket.
 * @param cb   Callback, or NULL to unregister.
 */
void tcp_state_cb(struct tcp_sock *sock, tcp_state_fn cb);

/**
 * @brief Close a TCP connection gracefully (4-way handshake).
 *
 * In ESTABLISHED, sends a FIN and enters FIN_WAIT_1; in CLOSE_WAIT
 * (peer closed first), sends a FIN and enters LAST_ACK.  If payload
 * is still queued, the FIN follows it.  When our FIN is acknowledged
 * the socket ends in CLOSED (via TIME_WAIT on the active-close side;
 * the PCB stays allocated for tcp_remove()).
 *
 * In LISTEN/SYN_RCVD/CLOSED there is no connection to close and
 * NET_ERR_CONN is returned (use tcp_remove() to discard the PCB).
 * Repeated calls while closing are harmless no-ops.
 *
 * @param sock Connected socket.
 * @return NET_ERR_OK when the FIN was sent or queued,
 *         NET_ERR_CONN if no connection exists,
 *         NET_ERR_MEM on allocation failure (retry).
 */
net_err_t tcp_close(struct tcp_sock *sock);

/**
 * @brief Send data on an established connection.
 *
 * Splits @p data into MSS-sized segments and queues them.  Flow
 * control applies: only what the peer's advertised window admits is
 * transmitted immediately; the rest waits in the unsent queue and
 * drains as acks slide snd_una and the peer opens its window (a
 * persist probe covers a closed window).  Queued data is
 * retransmitted like everything else on the unacked list.
 *
 * @param sock Connected socket.
 * @param data Payload to send.
 * @param len  Payload length in bytes.
 * @return NET_ERR_OK if @p data was accepted (queued and sent as the
 *         window permits), NET_ERR_CONN if not established,
 *         NET_ERR_MEM/NET_ERR_BUF on allocation failure (already
 *         queued segments stay in flight).
 */
net_err_t tcp_send(struct tcp_sock *sock, const void *data, uint16_t len);

#ifdef __cplusplus
}
#endif

#endif /* NET_TCP_H */
