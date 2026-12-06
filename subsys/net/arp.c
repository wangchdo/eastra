/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARP (Address Resolution Protocol) implementation
 *
 * Each cache entry is in one of three states:
 *
 *   EMPTY    No mapping held.
 *   PENDING  A request has been sent; packets queued on the entry's
 *            @c pending list are held until a reply arrives or the
 *            entry expires.
 *   STABLE   Mapping is known; @c age counts down to expiry.
 *
 * On cache miss, @c arp_output enqueues the packet on the entry's
 * @c pending list and broadcasts a request.  Subsequent packets for
 * the same IP stack on the same list.  When a reply arrives the entry
 * flips to STABLE and the queue is flushed.  The timer ages STABLE
 * entries and retransmits / drops PENDING ones.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/config.h>
#include <eas/sys/printk.h>

#include <eas/net/arp.h>
#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/nbuf.h>
#include <eas/net/net_if.h>
#include "memp.h"
#include "arp.h"
#include "net_if.h"

/** Maximum age (in timer ticks) for a stable entry. */
#define ARP_MAX_AGE CONFIG_ARP_MAX_AGE

#define ARP_PEND_POOL MEMPOOL_DESC(arp_pend_pool)

static struct arp_entry arp_table[CONFIG_ARP_TABLE_SIZE];
MEMPOOL_DECLARE(arp_pend_pool, CONFIG_ARP_PENDERPOOL_SIZE, sizeof(struct arp_pend));

void arp_init(void)
{
	memset(arp_table, 0, sizeof(arp_table));
	for (int i = 0; i < CONFIG_ARP_TABLE_SIZE; i++)
		slist_init(&arp_table[i].pending);

	memp_init(ARP_PEND_POOL);
}

/* Caller must hold net_lock.  One pass over the table:
 *   - If @p ip matches a non-empty entry (on @p iface when given),
 *     returns that index.
 *   - Otherwise tracks the best eviction candidate: an EMPTY slot
 *     wins, else the oldest STABLE entry.
 *   - Returns the match if found, else the eviction candidate, or
 *     -1 if the table holds no match and every slot is PENDING. */
static int find_available(uint32_t ip, struct net_if *iface)
{
	int empty = -1;
	int oldest = -1;
	uint16_t oldest_age = UINT16_MAX;
	for (int i = 0; i < CONFIG_ARP_TABLE_SIZE; i++) {
		struct arp_entry *e = &arp_table[i];

		if (e->state != ARP_STATE_EMPTY && e->ip == ip &&
		    (iface == NULL || e->iface == iface))
			return i;

		if (e->state == ARP_STATE_EMPTY) {
			if (empty < 0)
				empty = i;
		} else if (e->state == ARP_STATE_STABLE && e->age < oldest_age) {
			oldest_age = e->age;
			oldest = i;
		}
	}
	return empty >= 0 ? empty : oldest;
}

/* First EMPTY slot, or -1 when the table holds no free entry.
 * Third-party learning must use this (never find_available's
 * oldest-STABLE fallback): evicting a live entry -- typically the
 * default gateway -- on the strength of a passing ARP frame lets a
 * chatty or hostile LAN peer churn the whole table one packet at a
 * time. */
static int find_empty(void)
{
	for (int i = 0; i < CONFIG_ARP_TABLE_SIZE; i++) {
		if (arp_table[i].state == ARP_STATE_EMPTY)
			return i;
	}
	return -1;
}

static void make_stable(struct arp_entry *e, const uint8_t *mac)
{
	memcpy(e->mac, mac, ETH_ADDR_LEN);
	e->state = ARP_STATE_STABLE;
	e->age = ARP_MAX_AGE;
}

/* Caller must hold net_lock.  Free every nbuf queued on @p e. */
static void free_pending(struct arp_entry *e)
{
	struct slist_node *node;
	while ((node = slist_remove_head(&e->pending)) != NULL) {
		struct arp_pend *p = slist_entry(node, struct arp_pend, node);
		nbuf_free(p->nb);
		memp_free(ARP_PEND_POOL, p);
	}
}

/* Caller must hold net_lock.  Transmit every nbuf queued on @p e using
 * the now-stable mapping, then leave the list empty. */
static void flush_pending(struct arp_entry *e)
{
	struct slist_node *node;
	while ((node = slist_remove_head(&e->pending)) != NULL) {
		struct arp_pend *p = slist_entry(node, struct arp_pend, node);
		net_err_t err = net_ethernet_out(e->iface, e->mac, p->nb, ETH_TYPE_IPv4);
		if (err != NET_ERR_OK)
			nbuf_free(p->nb);
		memp_free(ARP_PEND_POOL, p);
	}
}

bool arp_lookup(struct net_if *iface, uint32_t ip, uint8_t *mac)
{
	if (mac == NULL)
		return false;

	net_lock();
	int idx = find_available(ip, iface);
	bool found = false;
	if (idx >= 0 && arp_table[idx].state == ARP_STATE_STABLE && arp_table[idx].ip == ip) {
		memcpy(mac, arp_table[idx].mac, ETH_ADDR_LEN);
		/* Refresh on use: an actively used mapping must not age
		 * out -- only peers that went quiet pay the
		 * re-resolution round trip. */
		arp_table[idx].age = ARP_MAX_AGE;
		found = true;
	}
	net_unlock();
	return found;
}

static net_err_t send_arp(struct net_if *iface, uint16_t opcode, const uint8_t *dst_hw,
			  uint32_t dst_ip)
{
	/* net_ethernet_out() pushes another ETH_HDR_LEN below the ARP
	 * header, so reserve room for both: pushing ETHARP_HDR_LEN here
	 * plus the Ethernet header later needs ETH_HDR_LEN + ETHARP_HDR_LEN
	 * bytes of headroom. */
	struct nbuf *nb = nbuf_alloc(ETH_HDR_LEN + ETHARP_HDR_LEN, 0);
	if (nb == NULL)
		return NET_ERR_MEM;

	struct etharp_hdr *arp = nbuf_push(nb, ETHARP_HDR_LEN);
	if (arp == NULL) {
		nbuf_free(nb);
		return NET_ERR_BUF;
	}

	arp->hwtype = net_htons(ARP_HW_ETHERNET);
	arp->proto = net_htons(ETH_TYPE_IPv4);
	arp->hwlen = ETH_ADDR_LEN;
	arp->protolen = 4;
	arp->opcode = net_htons(opcode);
	memcpy(arp->shwaddr, iface->hwaddr, ETH_ADDR_LEN);
	arp->sipaddr = iface->ip_addr;
	if (dst_hw != NULL)
		memcpy(arp->dhwaddr, dst_hw, ETH_ADDR_LEN);
	else
		memset(arp->dhwaddr, 0, ETH_ADDR_LEN);
	arp->dipaddr = dst_ip;

	uint8_t dst_mac[ETH_ADDR_LEN];
	if (opcode == ARP_REPLY)
		memcpy(dst_mac, dst_hw, ETH_ADDR_LEN);
	else
		memset(dst_mac, 0xFF, ETH_ADDR_LEN);

	net_err_t err = net_ethernet_out(iface, dst_mac, nb, ETH_TYPE_ARP);
	if (err != NET_ERR_OK)
		nbuf_free(nb);
	return err;
}

/* Caller must hold net_lock.  Queues @p nb on the pending entry for
 * @p ip (creating one if needed) and broadcasts an ARP request if the
 * entry is freshly created.  Consumes @p nb on success. */
static net_err_t enqueue_pending(struct net_if *iface, uint32_t ip, struct nbuf *nb)
{
	int idx = find_available(ip, iface);
	if (idx < 0)
		return NET_ERR_MEM; /* table full of pending entries */

	struct arp_entry *e = &arp_table[idx];

	struct arp_pend *p = memp_alloc(ARP_PEND_POOL);
	if (p == NULL)
		return NET_ERR_MEM;
	slist_node_init(&p->node);
	p->nb = nb;

	/* Matched an existing entry.  The state matters: an expired
	 * slot may still carry its old key (the timer clears the state
	 * first), and parking a packet on an EMPTY entry's queue leaks
	 * it -- nothing ever drains that queue and no request goes
	 * out.  Ghost keys fall through to the create path below. */
	if (e->state != ARP_STATE_EMPTY && e->ip == ip && (iface == NULL || e->iface == iface)) {
		if (e->state == ARP_STATE_STABLE) {
			/* Resolved between the lookup and the lock; send directly. */
			net_err_t err = net_ethernet_out(iface, e->mac, nb, ETH_TYPE_IPv4);
			memp_free(ARP_PEND_POOL, p);
			return err;
		}
		/* PENDING: just queue on the existing entry. */
		slist_append(&e->pending, &p->node);
		return NET_ERR_OK;
	}

	/* No match -- reuse the empty/oldest-stable slot (evicting a
	 * stable entry is safe; there is no pending queue to drain). */
	memset(e, 0, sizeof(*e));
	slist_init(&e->pending);
	e->ip = ip;
	e->iface = iface;
	e->state = ARP_STATE_PENDING;
	/* One knob, one countdown: the pending lifetime is
	 * CONFIG_ARP_PENDING_TIMEOUT ticks, one (re)transmission per
	 * tick (arp_tmr), and the final tick is the last probe's
	 * answer window -- the entry dies exactly on time with
	 * nothing idling. */
	e->age = CONFIG_ARP_PENDING_TIMEOUT;

	slist_append(&e->pending, &p->node);

	/* nb is queued now: consumed.  A failed request is retried by
	 * arp_tmr, so its error must not propagate (the caller no longer
	 * owns nb). */
	(void)send_arp(iface, ARP_REQUEST, NULL, ip);
	return NET_ERR_OK;
}

void arp_input(struct nbuf *nb, struct net_if *iface)
{
	if (nb == NULL || iface == NULL) {
		nbuf_free(nb);
		return;
	}

	if (nb->len < ETHARP_HDR_LEN) {
		nbuf_free(nb);
		return;
	}

	struct etharp_hdr *arp = nbuf_data(nb, 0);
	if (arp == NULL) {
		nbuf_free(nb);
		return;
	}

	if (net_ntohs(arp->hwtype) != ARP_HW_ETHERNET || net_ntohs(arp->proto) != ETH_TYPE_IPv4 ||
	    arp->hwlen != ETH_ADDR_LEN || arp->protolen != 4) {
		nbuf_free(nb);
		return;
	}

	uint16_t opcode = net_ntohs(arp->opcode);

	/* Validate before learning: anything but a request or a reply
	 * must not touch the cache. */
	if (opcode != ARP_REQUEST && opcode != ARP_REPLY) {
		nbuf_free(nb);
		return;
	}

	/* Cache the sender's mapping -- but only from packets that
	 * concern us: a request aimed at our address, or a reply (or
	 * probe answer) for a mapping we hold or are resolving.
	 * Third-party chatter on the link must not evict live entries
	 * (find_empty, never find_available's STABLE fallback). */
	if (arp->sipaddr != 0 && !net_is_broadcast_mac(arp->shwaddr)) {
		net_lock();
		int idx = find_available(arp->sipaddr, iface);
		if (idx >= 0 &&
		    (arp_table[idx].ip == arp->sipaddr || arp->dipaddr == iface->ip_addr)) {
			struct arp_entry *e = &arp_table[idx];
			bool matched = (e->state != ARP_STATE_EMPTY && e->ip == arp->sipaddr);

			if (!matched) {
				/* Learning a new mapping: only into a
				 * free slot -- and only for a packet
				 * addressed to us. */
				if (arp->dipaddr != iface->ip_addr || (idx = find_empty()) < 0) {
					net_unlock();
					goto dispatch;
				}
				e = &arp_table[idx];
				memset(e, 0, sizeof(*e));
				slist_init(&e->pending);
				e->ip = arp->sipaddr;
				e->iface = iface;
			}
			{
				bool was_pending = (e->state == ARP_STATE_PENDING);

				make_stable(e, arp->shwaddr);
				if (was_pending)
					flush_pending(e);
			}
		}
		net_unlock();
	}

dispatch:
	if (opcode == ARP_REQUEST && arp->dipaddr == iface->ip_addr)
		send_arp(iface, ARP_REPLY, arp->shwaddr, arp->sipaddr);

	nbuf_free(nb);
}

/* TX contract: like net_ethernet_out, nb is consumed only on success;
 * on error it is returned to the caller (ipv4_output's callers free
 * it themselves, e.g. the TCP tracked-segment path). */
net_err_t arp_output(struct net_if *iface, struct nbuf *nb, uint32_t dst_ip)
{
	if (iface == NULL || nb == NULL)
		return NET_ERR_ARG;

	dst_ip = net_if_next_hop(iface, dst_ip);

	/* Off-subnet with no gateway: the next hop is 0.0.0.0, which
	 * is not a resolvable target -- refuse before a nonsense
	 * request goes out (ipv4_output filters this today; the guard
	 * keeps arp_output safe behind the output hook forever). */
	if (dst_ip == 0)
		return NET_ERR_RTE;

	/* If destination is broadcast, use broadcast MAC. */
	if (ipv4_is_broadcast(iface, dst_ip) || dst_ip == 0xFFFFFFFFu) {
		uint8_t bcast[ETH_ADDR_LEN];
		memset(bcast, 0xFF, ETH_ADDR_LEN);
		return net_ethernet_out(iface, bcast, nb, ETH_TYPE_IPv4);
	}

	uint8_t mac[ETH_ADDR_LEN];
	if (arp_lookup(iface, dst_ip, mac))
		return net_ethernet_out(iface, mac, nb, ETH_TYPE_IPv4);

	/* Cache miss: queue on the pending entry and send a request. */
	net_lock();
	net_err_t err = enqueue_pending(iface, dst_ip, nb);
	net_unlock();

	return err;
}

void arp_tmr(void)
{
	net_lock();
	for (int i = 0; i < CONFIG_ARP_TABLE_SIZE; i++) {
		struct arp_entry *e = &arp_table[i];

		if (e->state == ARP_STATE_STABLE) {
			if (e->age > 0)
				e->age--;
			if (e->age == 0) {
				e->state = ARP_STATE_EMPTY;
				e->ip = 0; /* no ghost keys after expiry */
			}
		} else if (e->state == ARP_STATE_PENDING) {
			if (e->age > 0)
				e->age--;
			if (e->age == 0) {
				free_pending(e);
				e->state = ARP_STATE_EMPTY;
				e->ip = 0; /* no ghost keys after expiry */
			} else {
				/* One request per tick while the entry
				 * lives; the dying tick (age == 0) is
				 * the answer window for the last probe
				 * by construction. */
				send_arp(e->iface, ARP_REQUEST, NULL, e->ip);
			}
		}
	}
	net_unlock();
}

void arp_gratuitous(struct net_if *iface)
{
	if (iface == NULL)
		return;
	send_arp(iface, ARP_REQUEST, NULL, iface->ip_addr);
}
