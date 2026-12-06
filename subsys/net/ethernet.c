/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Ethernet framing layer implementation
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/sys/printk.h>
#include <eas/drivers/ethernet.h>

#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>

#include "arp.h"
#include "ipv4.h"

void net_eth_dev_init(struct net_if *iface)
{
	const struct device *dev = net_if_get_dev(iface);

	iface->hwaddr_len = NET_IF_MAC_LEN;
	iface->link_flags = NET_IF_FLAG_ETHERNET | NET_IF_FLAG_ETHARP | NET_IF_FLAG_BROADCAST;

	ethernet_get_mac(dev, iface->hwaddr);
	iface->mtu = ethernet_get_mtu(dev);
	iface->dev_output = ethernet_get_send_fn(dev);
	net_if_set_link_up(iface);
}

void net_ethernet_in(struct nbuf *nb, struct net_if *iface)
{
	if (nb == NULL || iface == NULL) {
		nbuf_free(nb);
		return;
	}

	if (nb->len < ETH_HDR_LEN) {
		nbuf_free(nb);
		return;
	}

	struct eth_hdr *eth = nbuf_data(nb, 0);
	if (eth == NULL) {
		nbuf_free(nb);
		return;
	}

	/* Tag broadcast/multicast frames for upper layers. */
	if (net_is_broadcast_mac(eth->dst))
		nb->flags |= NBUF_FLAG_BROADCAST;
	else if (net_is_multicast_mac(eth->dst))
		nb->flags |= NBUF_FLAG_MULTICAST;

	uint16_t type = net_ntohs(eth->type);

	/* Strip the Ethernet header. */
	nbuf_pull(nb, ETH_HDR_LEN);

	switch (type) {
		case ETH_TYPE_IPv4:
			ipv4_input(nb, iface);
			break;
		case ETH_TYPE_ARP:
			arp_input(nb, iface);
			break;
		default:
			nbuf_free(nb);
			break;
	}
}

net_err_t net_ethernet_out(struct net_if *iface, const uint8_t *dst_mac, struct nbuf *nb,
			   uint16_t type)
{
	if (iface == NULL || dst_mac == NULL || nb == NULL)
		return NET_ERR_ARG;

	/* Nothing in this stack fragments: a datagram beyond the
	 * device's MTU cannot go out and would corrupt the DMA (TCP
	 * sends are MSS-clamped; this catches the UDP path, which has
	 * no clamp).  @p nb is the IP datagram here -- the Ethernet
	 * header is pushed below -- and the drivers configure mtu in
	 * IP-datagram units (1500), so the check compares against it
	 * directly. */
	if (iface->mtu != 0 && nbuf_pktlen(nb) > (uint32_t)iface->mtu)
		return NET_ERR_VAL;

	struct eth_hdr *eth = nbuf_push(nb, ETH_HDR_LEN);
	if (eth == NULL)
		return NET_ERR_BUF;

	memcpy(eth->dst, dst_mac, ETH_ADDR_LEN);
	memcpy(eth->src, iface->hwaddr, ETH_ADDR_LEN);
	eth->type = net_htons(type);

	/* The frame is wire-complete from here on (see NBUF_FLAG_ETH_HDR:
	 * retransmits may resend it as-is). */
	nb->flags |= NBUF_FLAG_ETH_HDR;

	/* The driver contract is one flat frame in plain memory.  No TX
	 * builder produces chains yet, but if one does, linearize into a
	 * transient clone for the handoff: the original chain (possibly
	 * still referenced by a tracked TCP segment) stays untouched. */
	/* Error contract: a failed handoff returns the nbuf exactly as
	 * received -- the Ethernet header pushed above is unpushed and
	 * the flag cleared.  Callers re-queue failed frames; a header
	 * left in place would nest on the retry. */
	struct nbuf *tx = nb;

	if (nb->next != NULL) {
		tx = nbuf_clone(nb);
		if (tx == NULL) {
			nbuf_pull(nb, ETH_HDR_LEN);
			nb->flags &= ~NBUF_FLAG_ETH_HDR;
			return NET_ERR_MEM;
		}
	}

	/* Straight to the device's send op; the nbuf is ours to free
	 * once the frame is accepted (drivers copy internally). */
	net_err_t err = iface->dev_output(iface->dev, tx->payload, tx->len);
	if (tx != nb)
		nbuf_free(tx);
	if (err == NET_ERR_OK) {
		nbuf_free(nb);
	} else {
		nbuf_pull(nb, ETH_HDR_LEN);
		nb->flags &= ~NBUF_FLAG_ETH_HDR;
	}
	return err;
}
