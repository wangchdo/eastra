/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief netif layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef NET_IF_INTERNAL_H
#define NET_IF_INTERNAL_H

#define net_if_is_up(iface) ((iface)->flags & NET_IF_FLAG_UP)
/* Same policy as ipv4_nexthop(): on-subnet resolves to the
 * destination itself, off-subnet to the gateway -- which is 0
 * with no gateway set, i.e. undeliverable (the caller must
 * refuse; the old dst-fallback silently ARPed unreachable
 * addresses on Ethernet). */
#define net_if_next_hop(iface, dst_ip)                                                          \
	((((dst_ip) & (iface)->netmask) != ((iface)->ip_addr & (iface)->netmask)) ? (iface)->gw \
										  : (dst_ip))

#endif /* NET_IF_INTERNAL_H */