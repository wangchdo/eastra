/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief IPv4 layer implementation
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/sys/printk.h>

#include <eas/net/arp.h>
#include <eas/net/checksum.h>
#include <eas/net/err.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include <eas/net/prot.h>

#include "icmp.h"
#include "udp.h"
#include "tcp.h"
#include "net_if.h"

struct net_if *ipv4_route(uint32_t dst_ip)
{
	struct net_if *iface;

	/* First pass: on-subnet match against UP interfaces. */
	dlist_for_each_entry(&net_if_list, iface, struct net_if, list_node) {
		if (!net_if_is_up(iface))
			continue;
		if ((dst_ip & iface->netmask) == (iface->ip_addr & iface->netmask))
			return iface;
	}

	/* Off-subnet: needs a gateway.  Prefer the default interface
	 * when it has one, else the first UP interface that does --
	 * an interface without a gateway cannot deliver off-subnet
	 * traffic at all (ARP would query the unreachable remote IP
	 * forever). */
	if (net_if_default != NULL && net_if_is_up(net_if_default) && net_if_default->gw != 0)
		return net_if_default;
	dlist_for_each_entry(&net_if_list, iface, struct net_if, list_node) {
		if (net_if_is_up(iface) && iface->gw != 0)
			return iface;
	}
	return NULL;
}

uint32_t ipv4_nexthop(const struct net_if *iface, uint32_t dst_ip)
{
	if (iface == NULL)
		return 0;
	if ((dst_ip & iface->netmask) == (iface->ip_addr & iface->netmask))
		return dst_ip; /* on-subnet: the destination itself */
	return iface->gw;      /* off-subnet: the gateway, 0 = no route out */
}

bool ipv4_is_broadcast(struct net_if *iface, uint32_t ip)
{
	if (ip == 0xFFFFFFFFu)
		return true;
	if (iface != NULL && (ip == (iface->ip_addr | ~iface->netmask)))
		return true;
	return false;
}

bool ipv4_parse(const char *s, uint32_t *ip)
{
	if (s == NULL || ip == NULL)
		return false;

	uint32_t addr = 0;
	unsigned octet = 0, digits = 0;

	for (unsigned seen = 0;; s++) {
		if (*s >= '0' && *s <= '9') {
			octet = octet * 10u + (unsigned)(*s - '0');
			if (octet > 255u)
				return false;
			digits++;
			continue;
		}
		if (*s == '.' && digits > 0) {
			addr = (addr << 8) | octet;
			octet = 0;
			digits = 0;
			seen++;
			continue;
		}
		if (*s == '\0' && digits > 0 && seen == 3u) {
			addr = (addr << 8) | octet;
			*ip = net_htonl(addr);
			return true;
		}
		return false;
	}
}

void ipv4_input(struct nbuf *nb, struct net_if *iface)
{
	if (nb == NULL || iface == NULL) {
		nbuf_free(nb);
		return;
	}

	if (nb->len < IPv4_HDR_LEN) {
		nbuf_free(nb);
		return;
	}

	struct ipv4_hdr *ip = nbuf_data(nb, 0);
	if (ip == NULL) {
		nbuf_free(nb);
		return;
	}

	uint8_t ihl = ip->ver_ihl & 0x0F;
	if (ihl < 5 || ((ip->ver_ihl >> 4) & 0x0F) != 4) {
		nbuf_free(nb);
		return;
	}

	uint16_t ip_hdr_len = (uint16_t)ihl * 4u;
	if (nb->len < ip_hdr_len) {
		nbuf_free(nb);
		return;
	}

	uint16_t tot_len = net_ntohs(ip->tot_len);
	if (tot_len < ip_hdr_len || tot_len > nb->len) {
		nbuf_free(nb);
		return;
	}

	/* Verify header checksum. */
	if (net_chksum_ip(ip, ip_hdr_len) != 0) {
		nbuf_free(nb);
		return;
	}

	/* Accept if: destination is our IP, or broadcast, or we're
	 * configured with IP 0 (accept all). */
	bool accept = false;
	if (ip->dst == iface->ip_addr)
		accept = true;
	else if (ipv4_is_broadcast(iface, ip->dst))
		accept = true;
	else if (iface->ip_addr == 0)
		accept = true;

	if (!accept) {
		nbuf_free(nb);
		return;
	}

	/* Truncate to IP total length (in case of Ethernet padding).
	 * Keep the chain invariant (tot_len == len + successors):
	 * every RX today is single-node, but the nbuf helpers are
	 * chain-aware and must not see a lying tot_len. */
	nb->len = tot_len;
	nb->tot_len = tot_len;

	/* Strip the IP header. */
	uint32_t src_ip = ip->src;
	uint32_t dst_ip = ip->dst;
	uint8_t proto = ip->proto;

	nbuf_pull(nb, ip_hdr_len);

	switch (proto) {
		case IPv4_PROTO_UDP:
			udp_input(nb, iface, src_ip, dst_ip);
			break;
		case IPv4_PROTO_TCP:
			tcp_input(nb, iface, src_ip, dst_ip);
			break;
		case IPv4_PROTO_ICMP:
			icmp_input(nb, iface, src_ip, dst_ip);
			break;
		default: {
			/* Tell the sender we do not serve this protocol
			 * (RFC 792 destination unreachable, code 2).
			 * Quote from a stack copy of the header + the
			 * first payload bytes before the buffer goes. */
			uint8_t quote[IPv4_HDR_LEN + 8u];
			uint16_t payload = (uint16_t)(tot_len - ip_hdr_len);
			uint16_t qlen = (uint16_t)(IPv4_HDR_LEN + (payload > 8u ? 8u : payload));

			memcpy(quote, ip, qlen);
			nbuf_free(nb);
			icmp_dest_unreach(iface, src_ip, quote, qlen);
			break;
		}
	}
}

net_err_t ipv4_output(struct nbuf *nb, uint32_t src, uint32_t dst, uint8_t proto, uint8_t ttl,
		      uint8_t tos, struct net_if *iface)
{
	if (nb == NULL)
		return NET_ERR_ARG;

	/* Route: select the outgoing interface if not given, and compute
	 * the next-hop address (destination itself, or the gateway when
	 * off-subnet) for ARP.  Callers that pre-route (UDP, TCP) pass
	 * iface != NULL to skip the lookup; the next hop is still
	 * computed here so the subnet/gateway logic lives in one place. */
	if (iface == NULL) {
		iface = ipv4_route(dst);
		if (iface == NULL)
			return NET_ERR_RTE;
	}

	uint32_t nexthop = ipv4_nexthop(iface, dst);
	if (nexthop == 0)
		return NET_ERR_RTE; /* off-subnet with no gateway */

	if (src == 0)
		src = iface->ip_addr;

	if (ttl == 0)
		ttl = IPV4_DEFAULT_TTL;

	struct ipv4_hdr *ip = nbuf_push(nb, IPv4_HDR_LEN);
	if (ip == NULL)
		return NET_ERR_BUF;

	ip->ver_ihl = (4u << 4) | 5u;
	ip->tos = tos;
	/* Chain-aware: advertise the whole packet, not just the head
	 * node (single-node today, but the linearize-on-send paths
	 * tolerate chains and would under-report). */
	ip->tot_len = net_htons(nbuf_pktlen(nb));
	ip->id = 0;
	ip->frag_off = net_htons(IPv4_FLAG_DF);
	ip->ttl = ttl;
	ip->proto = proto;
	ip->chksum = 0;
	ip->src = src;
	ip->dst = dst;

	ip->chksum = net_chksum_ip(ip, IPv4_HDR_LEN);

	net_if_output_fn output = iface->output;

	if (output == NULL) {
		nbuf_pull(nb, IPv4_HDR_LEN); /* error contract: nb unchanged */
		return NET_ERR_IF;           /* no link-layer output installed */
	}
	net_err_t err = output(iface, nb, nexthop);

	if (err != NET_ERR_OK)
		nbuf_pull(nb, IPv4_HDR_LEN); /* error contract: nb unchanged */
	return err;
}
