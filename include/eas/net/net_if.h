/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network interface abstraction
 *
 * A @c struct net_if represents one network interface: the bound
 * hardware device (@c struct device), its link-layer view (MAC, MTU,
 * link flags), and the IP configuration (address, netmask, gateway)
 * with the IP-level output callback.  There is no separate net_dev
 * type -- the device-side fields live here directly, since drivers
 * interact with the stack through their @c struct device handle
 * alone.
 *
 * All interfaces are linked into a global list.  @c net_if_default
 * is used for routing when no better match is found.
 */

#ifndef NET_NET_IF_H
#define NET_NET_IF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/dlist.h>
#include <eas/device.h>
#include <eas/net/err.h>
#ifdef __cplusplus
extern "C" {
#endif

/** net_if flags (administrative state). */
#define NET_IF_FLAG_UP 0x01u

/** Ethernet MAC address length in bytes. */
#define NET_IF_MAC_LEN 6u

/** Maximum hardware address length (for future non-Ethernet links). */
#define NET_IF_MAX_HWADDR_LEN 6u

/** Link-layer capability / state flags (the device-side view). */
#define NET_IF_FLAG_BROADCAST 0x02u
#define NET_IF_FLAG_LINK_UP   0x04u
#define NET_IF_FLAG_ETHARP    0x08u
#define NET_IF_FLAG_ETHERNET  0x10u

struct nbuf;
struct net_if;

/** IP-layer output: build Ethernet header (via ARP) and send. */
typedef net_err_t (*net_if_output_fn)(struct net_if *iface, struct nbuf *nb, uint32_t dst_ip);
typedef net_err_t (*net_dev_output_fn)(const struct device *dev, const void *buf, size_t len);
typedef void (*net_dev_init_fn)(struct net_if *iface);

/** Status callback (link up/down, IP change). */
typedef void (*net_if_status_cb_fn)(struct net_if *iface);

struct net_if {
	struct dlist_node list_node;
	const struct device *dev;              /**< Bound hardware device.  */
	uint8_t hwaddr[NET_IF_MAX_HWADDR_LEN]; /**< Link-layer address (MAC). */
	uint8_t hwaddr_len;                    /**< Length of hwaddr, bytes. */
	uint16_t mtu;                          /**< Device MTU.              */
	uint8_t link_flags;                    /**< NET_IF_FLAG_{LINK_UP,...}*/
	uint32_t ip_addr;
	uint32_t netmask;
	uint32_t gw;
	uint8_t flags; /**< NET_IF_FLAG_UP, ...      */
	net_if_output_fn output;
	net_dev_output_fn dev_output;
	net_if_status_cb_fn status_cb;
};

/** Head of the global net_if list. */
extern struct dlist net_if_list;

/** Default interface for routing. */
extern struct net_if *net_if_default;

/**
 * @brief Add and register a network interface.
 *
 * @param iface   Caller-allocated net_if (zeroed by this function).
 * @param dev     Network device this interface binds to.
 * @param ipaddr  IPv4 address (network byte order).
 * @param netmask Subnet mask (network byte order).
 * @param gw      Default gateway (network byte order).
 * @return Pointer to @p iface on success, NULL on failure.
 *
 * @c iface->output is chosen from the device type: interfaces over
 * Ethernet devices (NET_IF_FLAG_ETHARP) get @c arp_output; other
 * link types must install their own hook before bringing the
 * interface up.
 */
struct net_if *net_if_add(struct net_if *iface, const struct device *dev, net_dev_init_fn init,
			  net_if_output_fn output, uint32_t ipaddr, uint32_t netmask, uint32_t gw);

/**
 * @brief Hand a received frame up the stack.
 *
 * The RX entry point for drivers: wraps @p frame in an nbuf
 * (allocating internally) and posts it to the net thread via
 * net_input().  Safe from ISR context.  The caller retains ownership
 * of @p frame (the data is copied), so DMA ring buffers can be
 * recycled immediately.
 *
 * Drivers reach this without a lookup by keeping the bound net_if
 * from registration time (e.g. as the IRQ handler argument).
 *
 * @param iface Interface bound to the receiving device.
 * @param frame Complete Ethernet frame (header at start).
 * @param len   Frame length in bytes.
 * @return NET_ERR_OK on success, NET_ERR_MEM if no buffer is
 *         available (frame dropped), NET_ERR_ARG on NULL arguments.
 */
net_err_t net_if_rx(struct net_if *iface, const void *frame, size_t len);

/**
 * @brief Remove an interface from the global list.
 */
void net_if_remove(struct net_if *iface);

/**
 * @brief Set the default interface for routing.
 */
void net_if_set_default(struct net_if *iface);

/**
 * @brief Set the interface administratively up.
 */
void net_if_set_up(struct net_if *iface);

/**
 * @brief Set the interface administratively down.
 */
void net_if_set_down(struct net_if *iface);

/**
 * @brief Report carrier (set the NET_IF_FLAG_LINK_UP link flag).
 */
void net_if_set_link_up(struct net_if *iface);

/**
 * @brief Report carrier loss (clear the NET_IF_FLAG_LINK_UP flag).
 */
void net_if_set_link_down(struct net_if *iface);

/**
 * @brief Change the IPv4 address.
 */
void net_if_set_ipaddr(struct net_if *iface, uint32_t ipaddr);

/**
 * @brief Change the subnet mask.
 */
void net_if_set_netmask(struct net_if *iface, uint32_t netmask);

/**
 * @brief Change the default gateway.
 */
void net_if_set_gw(struct net_if *iface, uint32_t gw);

/**
 * @brief Find the (first) interface bound to @p dev.
 *
 * RX drivers typically keep the bound net_if from registration time
 * (e.g. as the IRQ handler argument); this lookup is for callers
 * that only hold a device handle.
 *
 * @param dev Device to search for (the one passed to net_if_add()).
 * @return Bound net_if, or NULL if none.
 */
struct net_if *net_if_get_by_dev(const struct device *dev);

/**
 * @brief First registered interface.
 *
 * The registry keeps insertion order; this is the primary NIC on
 * single-network systems.
 *
 * @return The first registered interface, or NULL when none exists.
 */
struct net_if *net_if_first(void);

/* ---- Inline accessors ---------------------------------------------------*/

static inline const struct device *net_if_get_dev(const struct net_if *iface)
{
	return iface->dev;
}

static inline bool net_if_is_link_up(const struct net_if *iface)
{
	return (iface->link_flags & NET_IF_FLAG_LINK_UP) != 0;
}

static inline uint32_t net_if_ip_addr(const struct net_if *iface)
{
	return iface->ip_addr;
}

static inline uint32_t net_if_ip_mask(const struct net_if *iface)
{
	return iface->netmask;
}

static inline uint32_t net_if_ip_gw(const struct net_if *iface)
{
	return iface->gw;
}

static inline bool net_if_is_up(const struct net_if *iface)
{
	return (iface->flags & NET_IF_FLAG_UP) != 0;
}

#ifdef __cplusplus
}
#endif

#endif /* NET_NET_IF_H */
