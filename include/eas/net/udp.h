/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief UDP (User Datagram Protocol) layer
 *
 * Provides a callback-based raw API (similar to lwIP's udp_recv).
 * Each UDP socket (protocol control block) is associated with a local
 * port and an optional remote (for connected PCBs).  Incoming
 * datagrams are demultiplexed by local port and delivered to the
 * registered @c recv callback.
 *
 * The socket API (planned) will wrap this layer with blocking
 * semantics on top of the callback mechanism.
 *
 * @note Locking: every UDP API serializes internally against the
 * net thread with the core net lock (recursive) -- callers never
 * need to lock.  The recv callback runs in net-thread context with
 * the lock held: it must not block for long.
 */

#ifndef NET_UDP_H
#define NET_UDP_H

#include <stdint.h>

#include <eas/dlist.h>
#include <eas/net/err.h>
#include <eas/net/net_if.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nbuf;
struct udp_sock;

/**
 * @brief Receive callback invoked when a datagram arrives for @p sock.
 *
 * @param arg     User argument set via @c udp_recv().
 * @param sock     The socket that received the datagram.
 * @param nb      The datagram payload (UDP header already stripped).
 *                The callback owns @p nb and must free it.
 * @param src_ip  Source IPv4 (network byte order).
 * @param src_port Source port (host byte order).
 */
typedef void (*udp_recv_fn)(void *arg, struct udp_sock *sock, struct nbuf *nb, uint32_t src_ip,
			    uint16_t src_port);

struct udp_sock {
	struct dlist_node list_node; /**< Global UDP socket list.              */
	uint32_t local_ip;           /**< Bound local IP (0 = any).          */
	uint16_t local_port;         /**< Bound local port (host byte order).*/
	uint32_t remote_ip;          /**< Connected remote IP (0 = none).    */
	uint16_t remote_port;        /**< Connected remote port.             */
	uint8_t flags;               /**< UDP_FLAGS_* (unused for now).      */
	udp_recv_fn recv;            /**< Receive callback.                  */
	void *recv_arg;              /**< Callback argument.                 */
};

/** UDP socket flags. */
#define UDP_FLAGS_NOCHKSUM  0x01u
#define UDP_FLAGS_CONNECTED 0x02u

/**
 * @brief Initialize the UDP subsystem.
 */
void udp_init(void);

/**
 * @brief Allocate a new UDP socket.
 *
 * @return Pointer on success, NULL on failure.
 */
struct udp_sock *udp_new(void);

/**
 * @brief Free a UDP socket (removes it from the global list).
 */
void udp_remove(struct udp_sock *sock);

/**
 * @brief Bind a socket to a local IP and port.
 *
 * @param sock   socket to bind.
 * @param ip    Local IP (0 = any).
 * @param port  Local port (host byte order).
 * @return NET_ERR_OK or NET_ERR_USE if port is taken.
 */
net_err_t udp_bind(struct udp_sock *sock, uint32_t ip, uint16_t port);

/**
 * @brief Connect a socket to a remote IP and port.
 *
 * Connected PCBs only accept datagrams from the specified remote.
 *
 * @param sock   socket to connect.
 * @param ip    Remote IP (network byte order).
 * @param port  Remote port (host byte order).
 * @return NET_ERR_OK on success.
 */
net_err_t udp_connect(struct udp_sock *sock, uint32_t ip, uint16_t port);

/**
 * @brief Disconnect a socket (clears the remote endpoint).
 */
void udp_disconnect(struct udp_sock *sock);

/**
 * @brief Set the receive callback.
 *
 * @param sock  socket.
 * @param recv Callback function.
 * @param arg  User argument.
 */
void udp_recv(struct udp_sock *sock, udp_recv_fn recv, void *arg);

/**
 * @brief Send a datagram to a specific destination.
 *
 * @param sock       socket (must be bound).
 * @param nb        Payload data (at head).  Consumed on success.
 * @param dst_ip    Destination IP (network byte order).
 * @param dst_port  Destination port (host byte order).
 * @return NET_ERR_OK on success.
 */
net_err_t udp_sendto(struct udp_sock *sock, struct nbuf *nb, uint32_t dst_ip, uint16_t dst_port);

/**
 * @brief Send a datagram to the connected remote.
 *
 * @param sock  socket (must be connected).
 * @param nb   Payload data.  Consumed on success.
 */
net_err_t udp_send(struct udp_sock *sock, struct nbuf *nb);

#ifdef __cplusplus
}
#endif

#endif /* NET_UDP_H */
