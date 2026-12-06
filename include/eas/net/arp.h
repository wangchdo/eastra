/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Address Resolution Protocol (RFC 826)
 *
 * Maintains a fixed-size ARP cache mapping IPv4 addresses to Ethernet
 * MAC addresses.  When a packet needs to be sent and the destination
 * IP is not in the cache, an ARP request is broadcast and the packet
 * is pended until the reply arrives (or it times out).
 *
 * The ARP cache is protected by a critical section (IRQ lock) since
 * it is accessed from both the net thread and potentially from driver
 * RX contexts.
 *
 * @c arp_output() is the @c net_if->output hook: given an IP
 * packet, it resolves the destination MAC (via cache lookup or ARP
 * request) and transmits the Ethernet frame.
 */

#ifndef NET_ARP_H
#define NET_ARP_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/net/err.h>
#include <eas/net/net_if.h>

#ifdef __cplusplus
extern "C" {
#endif

struct nbuf;

/**
 * @brief Initialize the ARP subsystem.
 */
void arp_init(void);

/**
 * @brief ARP timer handler (call every 1 second).
 *
 * Ages cache entries; expires pending packets that timed out.
 */
void arp_tmr(void);

/**
 * @brief Resolve @p dst_ip and send @p nb.
 *
 * This is the @c net_if->output hook.  If the destination MAC is in
 * the ARP cache, the Ethernet frame is sent immediately.  Otherwise
 * an ARP request is broadcast and @p nb is queued (pended) until the
 * reply arrives.  If a previous packet is already pending, it is
 * dropped (only one pending packet at a time per the simple design).
 *
 * @param iface  Interface to send on.
 * @param nb     IP packet (IP header at head).  Consumed on success.
 * @param dst_ip Destination IPv4 (network byte order).
 * @return NET_ERR_OK on success, error code on failure.
 */
net_err_t arp_output(struct net_if *iface, struct nbuf *nb, uint32_t dst_ip);

/**
 * @brief Look up a MAC address for @p ip.
 *
 * @param iface  Interface (may be NULL for any).
 * @param ip     IPv4 (network byte order).
 * @param mac    Output buffer (ETH_ADDR_LEN bytes).
 * @return true if found, false if not in cache.
 */
bool arp_lookup(struct net_if *iface, uint32_t ip, uint8_t *mac);

/**
 * @brief Send a gratuitous ARP (announce our IP).
 */
void arp_gratuitous(struct net_if *iface);

#ifdef __cplusplus
}
#endif

#endif /* NET_ARP_H */
