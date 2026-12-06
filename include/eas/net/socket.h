/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BSD-style socket API over the raw TCP/UDP layers
 *
 * A small sequential socket interface in the POSIX shape: calls
 * return 0 / a byte count on success and a negative errno on
 * failure -- the mapping the stack's internal net_err_t values are
 * meant to feed at this boundary (see eas/net/err.h).
 *
 * The layer bridges the callback-based raw API (which runs in net
 * thread context) to blocking application threads: each socket owns
 * a semaphore the raw-API callbacks give, and blocked calls take.
 * Application threads must not hold the core net lock across these
 * calls -- the layer serializes with it internally.
 *
 * Supported today: AF_INET, SOCK_STREAM (TCP) and SOCK_DGRAM (UDP).
 * Datagram sockets deliver one datagram per recvfrom(); excess bytes
 * are dropped.  closesocket() performs a graceful TCP close and may
 * block briefly while the FIN handshake drains (bounded by the
 * TIME_WAIT dwell); datagram sockets close immediately.
 *
 * Streams need the peer to behave: send() only accepts bytes into
 * the stack (window and peer permitting) and recv() returns 0 once
 * the peer closed, so a connection reset surfaces as -ECONNRESET.
 *
 * Beyond the blocking calls, sockets support non-blocking operation
 * (fcntl O_NONBLOCK), receive/send timeouts and a last-error query
 * (setsockopt/getsockopt), and readiness multiplexing via poll() --
 * with select() layered on top of it.  poll()'s wait granularity is
 * SOCKET_CLOSE_POLL_MS: the layer has no per-socket state-changed
 * callback, so a sleeping rescan (the connect() idiom of this
 * stack) is what a timeout waits on.
 */

#ifndef NET_SOCKET_H
#define NET_SOCKET_H

#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Address family: IPv4 (the only one the stack speaks). */
#define AF_INET 1

/** Socket type: sequenced, reliable, connection-based byte stream. */
#define SOCK_STREAM 1

/** Socket type: connectionless, fixed-maximum-length datagrams. */
#define SOCK_DGRAM 2

typedef uint32_t socklen_t;
typedef uint32_t nfds_t;

/** Generic address; cast to struct sockaddr_in for AF_INET. */
struct sockaddr {
	uint16_t sa_family;
};

struct in_addr {
	uint32_t s_addr; /**< IPv4 address, network byte order. */
};

/** IPv4 socket address (ports and addresses in network byte order). */
struct sockaddr_in {
	uint16_t sin_family;     /**< AF_INET.                    */
	uint16_t sin_port;       /**< Port, network byte order.   */
	struct in_addr sin_addr; /**< Address, network byte order. */
	uint8_t sin_zero[8];     /**< Unused; must be zero.       */
};

/* ---- fcntl(): non-blocking mode ------------------------------------------ */

/* Our own ABI values (bare-metal builds have no system fcntl.h). */
#ifndef F_GETFL
#define F_GETFL 3
#endif
#ifndef F_SETFL
#define F_SETFL 4
#endif
#ifndef O_NONBLOCK
#define O_NONBLOCK 0x4000
#endif

/**
 * @brief Manipulate a socket's status flags.
 *
 * Only O_NONBLOCK is supported: set it with F_SETFL (other bits in
 * @p arg are ignored) and query it with F_GETFL.  A non-blocking
 * socket makes accept()/connect()/recv()/send() report -EAGAIN
 * instead of waiting; poll()/select() are unaffected.
 *
 * Named eas_fcntl, not fcntl: a toolchain libc (newlib, the
 * CONFIG_LIBC_EXTERNAL default) provides its own fcntl() and the
 * two collide at link time.  The fcntl() macro below keeps
 * existing call sites spelling fcntl(s, F_SETFL, ...).
 *
 * @return The flag word (F_GETFL), 0 (F_SETFL), or negative errno.
 */
int eas_fcntl(int s, int cmd, ...);

/** Socket-layer fcntl(): rewritten to eas_fcntl() (see above). */
#define fcntl(s, cmd, ...) eas_fcntl((s), (cmd)__VA_OPT__(, ) __VA_ARGS__)

/* ---- setsockopt() / getsockopt() ------------------------------------------ */

/* Our own ABI values, following the usual numbering. */
#ifndef SOL_SOCKET
#define SOL_SOCKET 0xFFF
#endif

/** Receive timeout (struct timeval); {0,0} blocks forever. */
#define SO_RCVTIMEO 0x1006
/** Send timeout (struct timeval); {0,0} = the built-in retry bound. */
#define SO_SNDTIMEO 0x1007
/** Last error of an asynchronous operation, read-and-report. */
#define SO_ERROR 0x1009

#ifndef IPPROTO_TCP
#define IPPROTO_TCP 6
#endif

/** Accepted and reported, but a no-op: the stack has no Nagle
 *  algorithm -- segments always go out immediately. */
#define TCP_NODELAY 1

/** Time specification for the SO_*TIMEO options. */
struct timeval {
	long tv_sec;  /**< Whole seconds.        */
	long tv_usec; /**< Microseconds [0, 1e6). */
};

/**
 * @brief Set a socket option.
 *
 * SOL_SOCKET: SO_RCVTIMEO / SO_SNDTIMEO bound how long accept(),
 * recv() and send() wait before returning -EAGAIN; @p optval is a
 * struct timeval whose {0,0} restores blocking-forever (and, for
 * send, the built-in retry bound).  IPPROTO_TCP: TCP_NODELAY is
 * accepted for stream sockets (stored, no functional effect).
 *
 * @return 0 or negative errno (-ENOPROTOOPT for unknown options).
 */
int setsockopt(int s, int level, int optname, const void *optval, socklen_t optlen);

/**
 * @brief Query a socket option.
 *
 * SO_ERROR reports the pending asynchronous error: -ECONNABORTED
 * once a stream connection died, 0 otherwise.  Timeouts come back
 * as struct timeval.  @p *optlen is updated with the written size.
 *
 * @return 0 or negative errno.
 */
int getsockopt(int s, int level, int optname, void *optval, socklen_t *optlen);

/* ---- poll() / select() ----------------------------------------------------- */

/* Our own ABI values, following the usual numbering. */
#ifndef POLLIN
#define POLLIN 0x001
#endif
#ifndef POLLOUT
#define POLLOUT 0x004
#endif
#ifndef POLLERR
#define POLLERR 0x008
#endif
#ifndef POLLHUP
#define POLLHUP 0x010
#endif
#ifndef POLLNVAL
#define POLLNVAL 0x020
#endif

/** One descriptor watched by poll(). */
struct pollfd {
	int fd;        /**< Socket descriptor.                          */
	short events;  /**< Requested POLLIN / POLLOUT.                 */
	short revents; /**< Returned: occurred events, or POLLNVAL.     */
};

/**
 * @brief Wait for readiness on a set of sockets.
 *
 * Streams report POLLIN when data is queued, the peer closed (recv
 * would return 0) or the connection died; POLLOUT once the
 * handshake reached ESTABLISHED.  Datagram sockets are always
 * writable and readable when a datagram is queued.  Unknown
 * descriptors report POLLNVAL.  Only requested events (plus
 * POLLNVAL) are reported in @p revents.
 *
 * @param fds      Array of pollfd entries; @p revents is filled in.
 * @param nfds     Number of entries.
 * @param timeout  -1 block until ready, 0 scan once, else
 *                 milliseconds to wait (granularity
 *                 SOCKET_CLOSE_POLL_MS).
 *
 * @return Number of entries with non-zero @p revents, or negative
 *         errno (0 on timeout).
 */
int poll(struct pollfd *fds, nfds_t nfds, int timeout);

/** Descriptor-set size for select(); descriptors are always smaller. */
#define FD_SETSIZE 32

/** A set of socket descriptors (select). */
typedef struct {
	uint32_t bits[FD_SETSIZE / 32];
} fd_set;

#define FD_SET(n, p)                                             \
	do {                                                     \
		if ((n) >= 0 && (n) < FD_SETSIZE)                \
			(p)->bits[(n) / 32] |= 1u << ((n) % 32); \
	} while (0)

#define FD_CLR(n, p)                                                \
	do {                                                        \
		if ((n) >= 0 && (n) < FD_SETSIZE)                   \
			(p)->bits[(n) / 32] &= ~(1u << ((n) % 32)); \
	} while (0)

#define FD_ISSET(n, p) \
	((n) >= 0 && (n) < FD_SETSIZE ? (int)(((p)->bits[(n) / 32] >> ((n) % 32)) & 1u) : 0)

#define FD_ZERO(p)                                                    \
	do {                                                          \
		for (unsigned int _i = 0; _i < FD_SETSIZE / 32; _i++) \
			(p)->bits[_i] = 0;                            \
	} while (0)

/**
 * @brief Wait for readiness (poll() in fd_set clothing).
 *
 * readfds maps to POLLIN, writefds to POLLOUT and exceptfds to
 * POLLERR / POLLNVAL.  @p nfds is accepted but not interpreted
 * (descriptors never reach FD_SETSIZE).  @p timeout is not modified
 * on return.
 *
 * @return Number of ready descriptors, 0 on timeout, negative errno.
 */
int select(int nfds, fd_set *readfds, fd_set *writefds, fd_set *exceptfds, struct timeval *timeout);

/**
 * @brief Create a socket.
 *
 * @param domain   AF_INET.
 * @param type     SOCK_STREAM (TCP) or SOCK_DGRAM (UDP).
 * @param protocol 0 (implied by type).
 * @return Socket descriptor (>= 0) or negative errno.
 */
int socket(int domain, int type, int protocol);

/**
 * @brief Bind a socket to a local address and port.
 *
 * Port 0 binds an ephemeral port.  @p addrlen is not interpreted
 * (AF_INET/sizeof(struct sockaddr_in) is implied).
 *
 * @return 0 or negative errno (-EADDRINUSE when taken).
 */
int bind(int s, const struct sockaddr *addr, socklen_t addrlen);

/**
 * @brief Mark a stream socket as accepting connections.
 *
 * The depth of the pending-connection queue is the stack's
 * CONFIG_TCP_BACKLOG, not @p backlog.
 *
 * @return 0 or negative errno.
 */
int listen(int s, int backlog);

/**
 * @brief Accept a connection on a listening socket.
 *
 * Blocks until a connection completes its handshake.  @p addr, when
 * non-NULL, receives the peer's address.
 *
 * @return A new socket descriptor, or negative errno.
 */
int accept(int s, struct sockaddr *addr, socklen_t *addrlen);

/**
 * @brief Connect a socket to a remote address.
 *
 * Streams: performs the TCP handshake, blocking until it completes
 * (or -ECONNREFUSED once the stack exhausts its SYN retries).
 * Datagrams: fixes the default peer for send()/recv().
 *
 * @return 0 or negative errno.
 */
int connect(int s, const struct sockaddr *addr, socklen_t addrlen);

/**
 * @brief Send data on a connected socket.
 *
 * Streams: queues @p len bytes into the stack; under memory pressure
 * it retries briefly, then returns -ENOMEM with nothing queued.
 * Datagram sockets must have been connected.
 *
 * @return Number of bytes accepted, or negative errno.
 */
int send(int s, const void *buf, size_t len);

/**
 * @brief Send a datagram to the given address.
 *
 * @return Number of bytes accepted, or negative errno.
 */
int sendto(int s, const void *buf, size_t len, const struct sockaddr *addr, socklen_t addrlen);

/**
 * @brief Receive data on a connected socket.
 *
 * Streams: copies queued received bytes, blocking when none are
 * available; returns 0 after the peer performed an orderly close.
 * Datagram sockets must have been connected.
 *
 * @return Number of bytes copied, 0 on orderly close, negative errno.
 */
int recv(int s, void *buf, size_t len);

/**
 * @brief Receive a datagram, reporting its source.
 *
 * Copies at most @p len bytes of the oldest queued datagram and
 * drops the rest of it.  @p src_addr, when non-NULL, receives the
 * sender's address.
 *
 * @return Number of bytes copied, or negative errno.
 */
int recvfrom(int s, void *buf, size_t len, struct sockaddr *src_addr, socklen_t *addrlen);

/**
 * @brief Close a socket and release its descriptor.
 *
 * Streams: performs the graceful close handshake; may block while
 * the connection drains (bounded by the stack's TIME_WAIT dwell).
 * Datagrams: immediate.
 *
 * @return 0 or negative errno.
 */
int closesocket(int s);

#ifdef __cplusplus
}
#endif

#endif /* NET_SOCKET_H */
