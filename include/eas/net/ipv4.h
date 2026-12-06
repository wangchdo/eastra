/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief IPv4 layer
 *
 * On RX, @c ipv4_input() validates the IP header, checks that
 * the destination is one of our addresses, and dispatches to the
 * upper-layer protocol (UDP, TCP, ICMP).
 *
 * On TX, @c ipv4_output() builds the IP header, computes the
 * checksum, routes the packet, and calls @c iface->output (which is
 * @c arp_output for Ethernet devices).  Interfaces without a
 * link-layer output hook fail with NET_ERR_IF.
 */

#ifndef IPV4_H
#define IPV4_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/net/err.h>
#include <eas/net/net_if.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nbuf;

/**
 * @brief Find the interface for reaching @p dst_ip.
 *
 * Longest-match style selection: the first UP interface whose subnet
 * contains @p dst_ip wins; otherwise the default interface.
 *
 * @param dst_ip   Destination IPv4 (network byte order).
 * @return Selected net_if, or NULL if no interface can serve the route.
 */
struct net_if *ipv4_route(uint32_t dst_ip);

/**
 * @brief Compute the link-layer next-hop IP for a routed destination.
 *
 * On-subnet destinations resolve to themselves; off-subnet
 * destinations resolve to the interface's gateway.  This is the
 * address ARP must resolve (NOT necessarily the packet's dst), and
 * what ipv4_output() hands to the link layer.
 *
 * @param iface  Egress interface (from ipv4_route()).
 * @param dst_ip Final destination (network byte order).
 * @return Next-hop IP, or 0 when off-subnet and no gateway is set
 *         (undeliverable).
 */
uint32_t ipv4_nexthop(const struct net_if *iface, uint32_t dst_ip);

/**
 * @brief Check if @p ip is an IPv4 broadcast address for @p iface.
 *
 * True for the limited broadcast 255.255.255.255 and for the iface's
 * directed subnet broadcast.
 *
 * @param iface Interface (NULL skips the directed-broadcast check).
 * @param ip    Address to test (network byte order).
 */
bool ipv4_is_broadcast(struct net_if *iface, uint32_t ip);

/**
 * @brief Parse a dotted-quad IPv4 address ("a.b.c.d").
 *
 * Strict: exactly four decimal octets separated by dots, each 0-255
 * with at least one digit; whitespace and trailing characters are
 * rejected.
 *
 * @param s   NUL-terminated string.
 * @param ip  Set to the parsed address (network byte order).
 * @return true when @p s is a valid dotted quad.
 */
bool ipv4_parse(const char *s, uint32_t *ip);

/**
 * @brief Transmit an IP packet.
 *
 * Builds the IPv4 header (with source address selected from @p iface),
 * computes the checksum, and calls @c iface->output (set to
 * @c arp_output by @c net_if_add for Ethernet devices) to send it.
 *
 * The nbuf must have enough headroom for the IP header (at least
 * IPv4_HDR_LEN bytes).  The caller fills in the transport-layer data
 * and passes the protocol number and destination IP.
 *
 * @param nb     Packet (transport data at head; IP header will be pushed).
 *               Consumed on success.
 * @param src    Source IP (0 to use interface's address).
 * @param dst    Destination IP (network byte order).
 * @param proto  Protocol (IPv4_PROTO_*).
 * @param ttl    Time-to-live (0 uses default 64).
 * @param tos    Type-of-service (0 is fine).
 * @param iface  Outgoing interface (NULL to route by destination).
 * @return NET_ERR_OK on success.
 */
net_err_t ipv4_output(struct nbuf *nb, uint32_t src, uint32_t dst, uint8_t proto, uint8_t ttl,
		      uint8_t tos, struct net_if *iface);

/** Default TTL for outgoing packets. */
#define IPV4_DEFAULT_TTL 64u

#ifdef __cplusplus
}
#endif

#endif /* IPV4_H */
