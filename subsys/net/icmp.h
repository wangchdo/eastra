/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ICMP layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef ICMP_INTERNAL_H
#define ICMP_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/net/err.h>
#include <eas/net/net_if.h>

struct nbuf;

/**
 * Handle one inbound ICMP message (payload of an IPv4 datagram).
 * Echo requests are answered; the latest echo reply is latched for
 * icmp_echo_reply_take().  Consumes @p nb on every path.
 */
void icmp_input(struct nbuf *nb, struct net_if *iface, uint32_t src_ip, uint32_t dst_ip);

/**
 * Send a destination-unreachable error (ICMP type 3) quoting the
 * original datagram, per RFC 792: [ICMP header][4 unused][IP header +
 * first 8 payload bytes].  Used by ipv4_input for unknown protocols.
 *
 * @param iface     Interface the original datagram arrived on.
 * @param dst_ip    Original sender (the error's destination).
 * @param orig_hdr  Original IP header (options included).
 * @param orig_len  Header + payload bytes available to quote; at most
 *                  IP header + 8 are sent.
 */
void icmp_dest_unreach(struct net_if *iface, uint32_t dst_ip, const uint8_t *orig_hdr,
		       uint16_t orig_len);

/**
 * Send one echo request.  Safe from any thread; replies are latched
 * and collected via icmp_echo_reply_take().
 *
 * @param dst_ip Destination (network byte order).
 * @param id     Identifier (host byte order).
 * @param seq    Sequence number (host byte order).
 */
net_err_t icmp_echo_request(uint32_t dst_ip, uint16_t id, uint16_t seq);

/**
 * Consume the latched echo reply if it matches @p id/@p seq.  One
 * outstanding ping at a time: a new reply overwrites a stale one.
 *
 * @param src_ip Set to the replier's address (may be NULL).
 * @return true when a matching reply was pending.
 */
bool icmp_echo_reply_take(uint16_t id, uint16_t seq, uint32_t *src_ip);

#endif /* ICMP_INTERNAL_H */
