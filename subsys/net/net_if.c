/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network interface (IP layer) management
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/dlist.h>

#include <eas/net/arp.h>
#include <eas/net/err.h>
#include <eas/net/nbuf.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>

struct dlist net_if_list = DLIST_INIT(net_if_list);
struct net_if *net_if_default = NULL;

static void net_if_invoke_status_cb(struct net_if *iface)
{
	if (iface->status_cb != NULL)
		iface->status_cb(iface);
}

struct net_if *net_if_add(struct net_if *iface, const struct device *dev, net_dev_init_fn init,
			  net_if_output_fn output, uint32_t ipaddr, uint32_t netmask, uint32_t gw)
{
	if (iface == NULL || dev == NULL)
		return NULL;

	memset(iface, 0, sizeof(*iface));

	/* Backfill the link-layer view from the driver ops (Ethernet
	 * devices only for now).  The link starts down; QEMU's e1000 has
	 * carrier as soon as CTL_SLU is set, so report it up right away. */
	iface->dev = dev;

	iface->ip_addr = ipaddr;
	iface->netmask = netmask;
	iface->gw = gw;

	if (init != NULL)
		init(iface);

	/* Link-layer output is picked by device type: Ethernet devices
	 * resolve the next hop through ARP.  Other link types (PPP,
	 * loopback, ...) leave output NULL and must install their own
	 * before the interface is brought up. */
	if (output == NULL && (iface->link_flags & NET_IF_FLAG_ETHERNET))
		iface->output = arp_output;
	else
		iface->output = output;

	dlist_node_init(&iface->list_node);

	dlist_append(&net_if_list, &iface->list_node);

	if (net_if_default == NULL)
		net_if_default = iface;

	net_if_invoke_status_cb(iface);
	return iface;
}

void net_if_remove(struct net_if *iface)
{
	if (iface == NULL)
		return;
	if (dlist_node_in_list(&iface->list_node))
		dlist_remove(&iface->list_node);
	if (net_if_default == iface) {
		struct dlist_node *node = dlist_peek_head(&net_if_list);
		net_if_default =
			(node != NULL) ? dlist_entry(node, struct net_if, list_node) : NULL;
	}
}

void net_if_set_default(struct net_if *iface)
{
	net_if_default = iface;
}

void net_if_set_up(struct net_if *iface)
{
	if (iface == NULL)
		return;
	if (!(iface->flags & NET_IF_FLAG_UP)) {
		iface->flags |= NET_IF_FLAG_UP;
		net_if_invoke_status_cb(iface);
	}
}

void net_if_set_down(struct net_if *iface)
{
	if (iface == NULL)
		return;
	if (iface->flags & NET_IF_FLAG_UP) {
		iface->flags &= ~NET_IF_FLAG_UP;
		net_if_invoke_status_cb(iface);
	}
}

void net_if_set_link_up(struct net_if *iface)
{
	if (iface == NULL)
		return;
	iface->link_flags |= NET_IF_FLAG_LINK_UP;
}

void net_if_set_link_down(struct net_if *iface)
{
	if (iface == NULL)
		return;
	iface->link_flags &= ~NET_IF_FLAG_LINK_UP;
}

void net_if_set_ipaddr(struct net_if *iface, uint32_t ipaddr)
{
	if (iface == NULL)
		return;
	iface->ip_addr = ipaddr;
	net_if_invoke_status_cb(iface);
}

void net_if_set_netmask(struct net_if *iface, uint32_t netmask)
{
	if (iface == NULL)
		return;
	iface->netmask = netmask;
	net_if_invoke_status_cb(iface);
}

void net_if_set_gw(struct net_if *iface, uint32_t gw)
{
	if (iface == NULL)
		return;
	iface->gw = gw;
	net_if_invoke_status_cb(iface);
}

struct net_if *net_if_get_by_dev(const struct device *dev)
{
	if (dev == NULL)
		return NULL;
	struct net_if *iface;
	dlist_for_each_entry(&net_if_list, iface, struct net_if, list_node) {
		if (iface->dev == dev)
			return iface;
	}
	return NULL;
}

struct net_if *net_if_first(void)
{
	struct dlist_node *node = dlist_peek_head(&net_if_list);

	return (node != NULL) ? dlist_entry(node, struct net_if, list_node) : NULL;
}

net_err_t net_if_rx(struct net_if *iface, const void *frame, size_t len)
{
	/* Unbound interfaces (a NIC beat net_init() to the first
	 * frame) have no stack side to process it: drop.  The length
	 * clamp keeps the ISR-facing entry point honest: nbuf sizes
	 * are uint16_t, and an oversized claim would fail nbuf_put
	 * only AFTER the (NULL) destination had been handed to
	 * memcpy. */
	if (iface == NULL || iface->dev == NULL || frame == NULL || len == 0 || len > 0xFFFFu)
		return NET_ERR_ARG;

	struct nbuf *nb = nbuf_alloc(0, len);
	if (nb == NULL)
		return NET_ERR_MEM;

	memcpy(nbuf_put(nb, (uint16_t)len), frame, len);

	return (net_input(iface, nb) == 0) ? NET_ERR_OK : NET_ERR_IF;
}
