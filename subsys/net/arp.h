/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARP layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef ARP_INTERNAL_H
#define ARP_INTERNAL_H

#include <eas/net/prot.h>
#include <eas/slist.h>

struct nbuf;
struct net_if;

/** ARP cache entry states. */
enum arp_state {
	ARP_STATE_EMPTY = 0,
	ARP_STATE_PENDING,
	ARP_STATE_STABLE,
};
struct arp_pend {
	struct slist_node node;
	struct nbuf *nb;
};

struct arp_entry {
	uint32_t ip;
	uint8_t mac[ETH_ADDR_LEN];
	uint8_t state;
	uint16_t age; /* STABLE/PENDING: ticks until expiry/death */
	struct net_if *iface;
	struct slist pending; /* PENDING: queued nbufs awaiting resolution */
};

void arp_input(struct nbuf *nb, struct net_if *iface);

#endif /* ARP_INTERNAL_H */
