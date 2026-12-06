/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DHCP client (RFC 2131) over the BSD socket layer
 */

#ifndef EAS_NET_DHCP_H
#define EAS_NET_DHCP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct net_if;

/** One acquired lease.  Addresses are in network byte order, ready
 *  for the net_if_set_*() family. */
struct eas_dhcp_lease {
	uint32_t ip;         /**< Our assigned address (yiaddr).      */
	uint32_t netmask;    /**< Option 1 (255.255.255.0 if absent). */
	uint32_t gw;         /**< Option 3 (0 = none offered).        */
	uint32_t dns;        /**< Option 6, first server (0 = none).  */
	uint32_t server_id;  /**< Option 54, the DHCP server itself.  */
	uint32_t lease_secs; /**< Option 51 (0 = not offered).       */
};

/**
 * @brief Acquire a lease on @p iface (blocking).
 *
 * Brings the interface up unaddressed, then runs the classic
 * DISCOVER -> OFFER -> REQUEST -> ACK exchange against
 * CONFIG_DHCP_RETRIES attempts, each phase waiting up to
 * CONFIG_DHCP_TIMEOUT_MS.  On success the lease is applied to the
 * interface (address, netmask, gateway) and copied into @p lease
 * when non-NULL.  The interface is left UP but unconfigured on
 * failure, so a caller may fall back to static configuration
 * afterwards.
 *
 * Renewal is not scheduled automatically: call again (e.g. at T1)
 * to re-acquire -- the exchange restarts from DISCOVER.
 *
 * @param iface Interface to configure (typically net_if_first()).
 * @param lease Output copy of the lease (may be NULL).
 *
 * @return 0 on success; -1 when no lease could be acquired.
 */
int eas_dhcp_acquire(struct net_if *iface, struct eas_dhcp_lease *lease);

/**
 * @brief Fetch the last successfully acquired lease.
 *
 * net_config acquires the boot lease on the application's behalf;
 * this hands a late copy to anyone asking "who served me?" (e.g.
 * to derive the link peer from server_id/gateway).
 *
 * @param out Lease copy (may be NULL to just probe).
 *
 * @return true when a lease has been acquired at least once.
 */
bool eas_dhcp_last_lease(struct eas_dhcp_lease *out);

#ifdef __cplusplus
}
#endif

/**
 * @brief The DNS server learned from the last DHCP lease (option 6).
 *
 * @return The server address (network byte order), or 0 when no
 *         lease has been acquired or the server did not offer one.
 */
uint32_t eas_dhcp_dns_server(void);

#endif /* EAS_NET_DHCP_H */
