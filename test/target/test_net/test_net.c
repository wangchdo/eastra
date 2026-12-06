/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "test_net" shell command -- net stack unit tests
 *
 * Loopback-free unit checks of the stack plumbing that need no
 * hardware: nbuf push/pull/put semantics, nbuf chaining (cat/chain,
 * chain-aware free, pullup, append, copyout, chained checksums),
 * net_if add/route/broadcast (gateway semantics included), byte-order
 * helpers, IPv4 address parsing, IPv4 input validation (bad
 * checksum, unknown protocol -> ICMP unreachable), ICMP echo
 * replies, UDP demux and the ARP resolve flow (request, pending
 * queue, reply, flush).
 *
 * TCP tests (passive handshake unit test + on-wire client/server
 * handshake) live in test_tcp.c as a separate "test_tcp" shell
 * command.  The on-wire UDP echo test lives in test_udp.c.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/config.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#include <eas/net/arp.h>
#include <eas/net/checksum.h>
#include <eas/net/dns.h>
#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/prot.h>
#include <eas/net/udp.h>

/* Internal interface (subsys/net): ipv4_input() for the injection
 * tests below. */
#include "ipv4.h"

#include "test_assert.h"

EAS_TEST_DEFINE_COUNTER();

/* ---- nbuf --------------------------------------------------------------- */

static void test_nbuf_put_push_pull(void)
{
	struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, 128);
	TEST_ASSERT_NOT_NULL(nb, "nbuf_alloc failed");

	/* put: publish received bytes. */
	uint8_t *rx = nbuf_put(nb, 10);
	TEST_ASSERT_NOT_NULL(rx, "nbuf_put(10) failed");
	TEST_ASSERT_EQ(nb->len, 10, "len after put");
	memset(rx, 0xAB, 10);

	/* put beyond capacity must fail. */
	TEST_ASSERT_NULL(nbuf_put(nb, nb->size + 1), "put beyond size accepted");

	/* pull: strip. */
	void *old = nbuf_pull(nb, 4);
	TEST_ASSERT_NOT_NULL(old, "nbuf_pull(4) failed");
	TEST_ASSERT_EQ(nb->len, 6, "len after pull");
	TEST_ASSERT_EQ(((uint8_t *)old)[0], 0xAB, "stripped data wrong");

	/* push: prepend. */
	uint8_t *hdr = nbuf_push(nb, 4);
	TEST_ASSERT_NOT_NULL(hdr, "nbuf_push(4) failed");
	TEST_ASSERT_EQ(nb->len, 10, "len after push");
	memset(hdr, 0xCD, 4);
	TEST_ASSERT_EQ(nb->payload[0], 0xCD, "pushed byte wrong");
	TEST_ASSERT_EQ(nb->payload[4], 0xAB, "payload shifted wrong");

	/* push beyond headroom must fail. */
	TEST_ASSERT_NULL(nbuf_push(nb, nb->size + 1), "push beyond size accepted");

	nbuf_free(nb);
	printk("  nbuf put/push/pull OK\n");
}

static void test_nbuf_refcount(void)
{
	struct nbuf *nb = nbuf_alloc(0, 16);
	TEST_ASSERT_NOT_NULL(nb, "nbuf_alloc failed");
	TEST_ASSERT_EQ(nb->ref, 1, "initial refcount");

	nbuf_ref(nb);
	nbuf_free(nb);
	TEST_ASSERT_EQ(nb->ref, 1, "refcount after one free");
	nbuf_free(nb);
	printk("  nbuf refcount OK\n");
}

/* ---- nbuf chaining ------------------------------------------------------- */

static void test_nbuf_chain_basic(void)
{
	uint8_t ref[16], out[16];
	struct nbuf *a = nbuf_alloc(0, 8);
	struct nbuf *b = nbuf_alloc(0, 8);

	TEST_ASSERT_NOT_NULL(a, "nbuf_alloc(a) failed");
	TEST_ASSERT_NOT_NULL(b, "nbuf_alloc(b) failed");

	uint8_t *pa = nbuf_put(a, 8);
	uint8_t *pb = nbuf_put(b, 8);

	for (int i = 0; i < 8; i++) {
		pa[i] = (uint8_t)i;
		pb[i] = (uint8_t)(8 + i);
		ref[i] = (uint8_t)i;
		ref[8 + i] = (uint8_t)(8 + i);
	}

	TEST_ASSERT_EQ(nbuf_pktlen(a), 8, "flat pktlen");
	nbuf_cat(a, b);
	TEST_ASSERT_EQ(a->next == b, 1, "cat did not link the tail");
	TEST_ASSERT_EQ(nbuf_pktlen(a), 16, "chained pktlen");
	TEST_ASSERT_EQ(b->tot_len, 8, "tail node tot_len");

	memset(out, 0xEE, sizeof(out));
	TEST_ASSERT_EQ(nbuf_copyout(a, 0, out, 16), 16, "copyout full");
	TEST_ASSERT_EQ(memcmp(out, ref, 16), 0, "copyout bytes wrong");

	memset(out, 0xEE, sizeof(out));
	TEST_ASSERT_EQ(nbuf_copyout(a, 5, out, 6), 6, "copyout across seam");
	TEST_ASSERT_EQ(memcmp(out, ref + 5, 6), 0, "seam bytes wrong");

	TEST_ASSERT_EQ(nbuf_copyout(a, 12, out, 8), 4, "copyout clamps at chain end");
	TEST_ASSERT_EQ(nbuf_copyout(a, 20, out, 4), 0, "copyout past end");

	/* copyin within the existing data region, across the seam */
	uint8_t patch[4] = {0xA1, 0xA2, 0xA3, 0xA4};

	TEST_ASSERT_EQ(nbuf_copyin(a, 6, patch, 4), NET_ERR_OK, "copyin rejected");
	nbuf_copyout(a, 6, out, 4);
	TEST_ASSERT_EQ(memcmp(out, patch, 4), 0, "copyin bytes wrong");
	TEST_ASSERT_EQ(nbuf_copyin(a, 14, patch, 4), NET_ERR_ARG, "copyin past tot_len accepted");

	/* one free drops the whole chain */
	nbuf_free(a);
	printk("  nbuf chain basics OK\n");
}

static void test_nbuf_chain_refcount(void)
{
	struct nbuf *a = nbuf_alloc(0, 4);
	struct nbuf *t = nbuf_alloc(0, 4);

	TEST_ASSERT_NOT_NULL(a, "nbuf_alloc(a) failed");
	TEST_ASSERT_NOT_NULL(t, "nbuf_alloc(t) failed");

	nbuf_put(a, 2);
	nbuf_put(t, 2);

	/* nbuf_chain keeps the caller's tail reference */
	nbuf_chain(a, t);
	TEST_ASSERT_EQ(t->ref, 2, "chain did not ref the tail");

	/* freeing the head must stop at the surviving shared tail */
	nbuf_free(a);
	TEST_ASSERT_EQ(t->ref, 1, "shared tail died with the head");
	TEST_ASSERT_EQ(t->len, 2, "tail node mangled");

	/* a reffed head pins its whole chain */
	struct nbuf *h = nbuf_alloc(0, 4);
	struct nbuf *tail = nbuf_alloc(0, 4);

	nbuf_put(h, 1);
	nbuf_put(tail, 1);
	nbuf_cat(h, tail);
	nbuf_ref(h);
	nbuf_free(h);
	TEST_ASSERT_EQ(h->ref, 1, "reffed head freed");
	TEST_ASSERT_EQ(nbuf_pktlen(h), 2, "chain behind reffed head collapsed");
	nbuf_free(h);
	printk("  nbuf chain refcount OK\n");
}

static void test_nbuf_pullup(void)
{
	uint8_t ref[16];
	struct nbuf *a = nbuf_alloc(NET_NBUF_HEADROOM, 4);
	struct nbuf *b = nbuf_alloc(0, 12);

	TEST_ASSERT_NOT_NULL(a, "nbuf_alloc(a) failed");
	TEST_ASSERT_NOT_NULL(b, "nbuf_alloc(b) failed");

	uint8_t *pa = nbuf_put(a, 4);
	uint8_t *pb = nbuf_put(b, 12);

	for (int i = 0; i < 16; i++)
		ref[i] = (uint8_t)i;
	memcpy(pa, ref, 4);
	memcpy(pb, ref + 4, 12);
	nbuf_cat(a, b);

	/* 8 contiguous bytes must gather the 4-byte head plus 4 from the tail */
	struct nbuf *nb = nbuf_pullup(a, 8);

	TEST_ASSERT_NOT_NULL(nb, "pullup failed");
	TEST_ASSERT_NE(nb, a, "pullup reused the consumed head");
	TEST_ASSERT_EQ(nb->len, 8, "head len after pullup");
	TEST_ASSERT_EQ(nb->next == b, 1, "pullup lost the remainder");
	TEST_ASSERT_EQ(nbuf_pktlen(nb), 16, "pktlen not preserved");
	TEST_ASSERT_EQ(memcmp(nb->payload, ref, 8), 0, "prefix not contiguous");
	TEST_ASSERT_EQ(b->len, 8, "remainder not trimmed");
	TEST_ASSERT_EQ(nbuf_headroom(nb), NET_NBUF_HEADROOM, "headroom lost");

	uint8_t out[16];

	nbuf_copyout(nb, 0, out, 16);
	TEST_ASSERT_EQ(memcmp(out, ref, 16), 0, "data mangled by pullup");
	nbuf_free(nb);

	/* already-contiguous prefix: identity */
	struct nbuf *c = nbuf_alloc(0, 8);

	nbuf_put(c, 6);
	TEST_ASSERT_EQ(nbuf_pullup(c, 4) == c, 1, "pullup copied a contiguous prefix");
	nbuf_free(c);

	/* beyond tot_len: fails, chain untouched */
	struct nbuf *d = nbuf_alloc(0, 4);
	struct nbuf *e = nbuf_alloc(0, 4);

	nbuf_put(d, 2);
	nbuf_put(e, 2);
	nbuf_cat(d, e);
	TEST_ASSERT_NULL(nbuf_pullup(d, 8), "pullup beyond tot_len accepted");
	TEST_ASSERT_EQ(nbuf_pktlen(d), 4, "chain mangled by failed pullup");
	nbuf_free(d);

	/* The L2 tags live on the head; the rebuilt head must keep
	 * them (TCP drops multicast segments by that flag). */
	struct nbuf *f = nbuf_alloc(0, 4);
	struct nbuf *g = nbuf_alloc(0, 8);

	TEST_ASSERT_NOT_NULL(f, "flags alloc(f) failed");
	TEST_ASSERT_NOT_NULL(g, "flags alloc(g) failed");
	memcpy(nbuf_put(f, 4), ref, 4);
	memcpy(nbuf_put(g, 8), ref + 4, 8);
	nbuf_cat(f, g);
	f->flags = NBUF_FLAG_MULTICAST;

	struct nbuf *fg = nbuf_pullup(f, 8);

	TEST_ASSERT_NOT_NULL(fg, "flags pullup failed");
	TEST_ASSERT_EQ(fg->flags, NBUF_FLAG_MULTICAST, "pullup dropped the L2 flags");
	nbuf_free(fg);
	printk("  nbuf pullup OK\n");
}

static void test_nbuf_append(void)
{
	uint8_t ref[12], out[12];
	struct nbuf *nb = nbuf_alloc(0, 4);

	TEST_ASSERT_NOT_NULL(nb, "nbuf_alloc failed");

	for (int i = 0; i < 12; i++)
		ref[i] = (uint8_t)i;

	uint8_t *p = nbuf_put(nb, 2);

	p[0] = ref[0];
	p[1] = ref[1];

	/* 2 bytes fit the head node's tail room, 8 go to a new tail node */
	TEST_ASSERT_EQ(nbuf_append(nb, ref + 2, 10) == nb, 1, "append failed");
	TEST_ASSERT_EQ(nbuf_pktlen(nb), 12, "pktlen after append");
	TEST_ASSERT_NOT_NULL(nb->next, "append did not chain");
	TEST_ASSERT_EQ(nb->len, 4, "head node not filled first");

	nbuf_copyout(nb, 0, out, 12);
	TEST_ASSERT_EQ(memcmp(out, ref, 12), 0, "append bytes wrong");

	/* oversize (> 0xFFFF) or NULL data is rejected without touching the chain */
	TEST_ASSERT_NULL(nbuf_append(nb, NULL, 0x10000u), "oversize append accepted");
	TEST_ASSERT_EQ(nbuf_pktlen(nb), 12, "chain mangled by rejected append");

	nbuf_free(nb);

	/* Appending into a multi-node chain: bytes that land in the
	 * LAST node's tail room must raise tot_len on every node
	 * ahead of it, not just the last. */
	struct nbuf *h2 = nbuf_alloc(0, 4);
	struct nbuf *t2 = nbuf_alloc(0, 8);

	TEST_ASSERT_NOT_NULL(h2, "chain alloc(h2) failed");
	TEST_ASSERT_NOT_NULL(t2, "chain alloc(t2) failed");
	memcpy(nbuf_put(h2, 4), ref, 4);     /* head: full, no tail room */
	memcpy(nbuf_put(t2, 2), ref + 4, 2); /* tail: 6 bytes of room */
	nbuf_cat(h2, t2);

	TEST_ASSERT_EQ(nbuf_pktlen(h2), 6, "chain pktlen before append");
	TEST_ASSERT_EQ(nbuf_append(h2, ref + 6, 5) == h2, 1, "chain append failed");
	TEST_ASSERT_EQ(t2->len, 7, "tail room not used");
	TEST_ASSERT_EQ(nbuf_pktlen(h2), 11, "chain pktlen after append");
	TEST_ASSERT_EQ(nbuf_copyout(h2, 0, out, 11), 11, "chain append short copy");
	TEST_ASSERT_EQ(memcmp(out, ref, 11), 0, "chain append bytes wrong");
	nbuf_free(h2);
	printk("  nbuf append OK\n");
}

static void test_nbuf_clone(void)
{
	uint8_t ref[24], out[24];
	struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, 8);
	struct nbuf *mid = nbuf_alloc(0, 8);
	struct nbuf *tail = nbuf_alloc(0, 8);

	TEST_ASSERT_NOT_NULL(nb, "clone alloc(head) failed");
	TEST_ASSERT_NOT_NULL(mid, "clone alloc(mid) failed");
	TEST_ASSERT_NOT_NULL(tail, "clone alloc(tail) failed");

	for (int i = 0; i < 24; i++)
		ref[i] = (uint8_t)(0xA0 + i);
	memcpy(nbuf_put(nb, 8), ref, 8);
	memcpy(nbuf_put(mid, 8), ref + 8, 8);
	memcpy(nbuf_put(tail, 8), ref + 16, 8);
	nbuf_cat(nb, mid);
	nbuf_cat(nb, tail);

	TEST_ASSERT_EQ(nbuf_pktlen(nb), 24, "source pktlen");
	nb->flags = NBUF_FLAG_BROADCAST;

	struct nbuf *copy = nbuf_clone(nb);

	TEST_ASSERT_NOT_NULL(copy, "clone of a chain failed");
	TEST_ASSERT_NULL(copy->next, "clone is not flat");
	TEST_ASSERT_EQ(copy->len, 24, "clone len");
	TEST_ASSERT_EQ(nbuf_pktlen(copy), 24, "clone pktlen");
	TEST_ASSERT_EQ(nbuf_headroom(copy), NET_NBUF_HEADROOM, "clone headroom");
	TEST_ASSERT_EQ(copy->flags, NBUF_FLAG_BROADCAST, "clone flags");

	nbuf_copyout(copy, 0, out, 24);
	TEST_ASSERT_EQ(memcmp(out, ref, 24), 0, "clone content");

	/* the source chain is untouched: still three nodes, same view */
	TEST_ASSERT_EQ(nbuf_pktlen(nb), 24, "source mangled by clone");
	TEST_ASSERT_EQ(nb->next == mid, 1, "source chain re-linked");

	nbuf_free(copy);
	nbuf_free(nb);
	printk("  nbuf clone OK\n");
}

/* ---- TX error contract: a failed egress returns the nbuf exactly
 * as received (headers pushed for the attempt are unpushed), so
 * callers may re-queue it for a retry. */

static net_err_t test_fail_dev_output(const struct device *dev, const void *buf, size_t len)
{
	(void)dev;
	(void)buf;
	(void)len;
	return NET_ERR_IF;
}

static net_err_t test_fail_ip_output(struct net_if *iface, struct nbuf *nb, uint32_t next)
{
	(void)iface;
	(void)nb;
	(void)next;
	return NET_ERR_IF;
}

static void test_tx_error_contract(void)
{
	static struct device fail_dev;
	static struct net_if fail_if;

	memset(&fail_dev, 0, sizeof(fail_dev));
	net_if_add(&fail_if, &fail_dev, NULL, NULL, NET_MAKE_IP(192, 168, 77, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&fail_if);
	fail_if.link_flags |= NET_IF_FLAG_ETHERNET;
	uint8_t mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x77, 0x01};

	memcpy(fail_if.hwaddr, mac, ETH_ADDR_LEN);
	fail_if.hwaddr_len = NET_IF_MAC_LEN;
	fail_if.mtu = 1500;
	fail_if.dev_output = test_fail_dev_output;

	/* L2: net_ethernet_out pushes the Ethernet header before the
	 * driver handoff; the failed handoff must unpush it. */
	struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, 8);

	TEST_ASSERT_NOT_NULL(nb, "L2 contract alloc failed");
	memcpy(nbuf_put(nb, 8), "L2TEST!!", 8);
	net_err_t err = net_ethernet_out(&fail_if, mac, nb, ETH_TYPE_IPv4);

	TEST_ASSERT_EQ(err, (long)NET_ERR_IF, "failing dev_output not reported");
	TEST_ASSERT_EQ(nb->len, 8, "ETH header left pushed on failure");
	TEST_ASSERT_EQ(nb->tot_len, 8, "ETH tot_len changed on failure");
	TEST_ASSERT_EQ(nbuf_headroom(nb), NET_NBUF_HEADROOM, "ETH headroom changed on failure");
	TEST_ASSERT_EQ(nb->flags & NBUF_FLAG_ETH_HDR, 0, "ETH_HDR flag left set on failure");
	TEST_ASSERT_EQ(memcmp(nb->payload, "L2TEST!!", 8), 0, "L2 payload moved");
	nbuf_free(nb);

	/* L3: ipv4_output pushes the IP header before the link-layer
	 * hook; the failing hook must leave it unpushed. */
	fail_if.output = test_fail_ip_output;
	nb = nbuf_alloc(NET_NBUF_HEADROOM, 8);
	TEST_ASSERT_NOT_NULL(nb, "L3 contract alloc failed");
	memcpy(nbuf_put(nb, 8), "L3TEST!!", 8);
	err = ipv4_output(nb, fail_if.ip_addr, NET_MAKE_IP(192, 168, 77, 7), IPv4_PROTO_UDP, 0, 0,
			  &fail_if);
	TEST_ASSERT_EQ(err, (long)NET_ERR_IF, "failing output hook not reported");
	TEST_ASSERT_EQ(nb->len, 8, "IP header left pushed on failure");
	TEST_ASSERT_EQ(nb->tot_len, 8, "IP tot_len changed on failure");
	TEST_ASSERT_EQ(nbuf_headroom(nb), NET_NBUF_HEADROOM, "IP headroom changed on failure");
	TEST_ASSERT_EQ(memcmp(nb->payload, "L3TEST!!", 8), 0, "L3 payload moved");
	nbuf_free(nb);

	net_if_remove(&fail_if);
	printk("  tx error contract (L2/L3) OK\n");
}

static void test_nbuf_chksum_chain(void)
{
	uint8_t data[21];

	for (int i = 0; i < (int)sizeof(data); i++)
		data[i] = (uint8_t)(i * 7u + 3u);

	/* flat reference over the whole stream */
	struct nbuf *flat = nbuf_alloc(0, sizeof(data));

	TEST_ASSERT_NOT_NULL(flat, "nbuf_alloc(flat) failed");
	memcpy(nbuf_put(flat, sizeof(data)), data, sizeof(data));

	const uint32_t src = NET_MAKE_IP(10, 0, 2, 15);
	const uint32_t dst = NET_MAKE_IP(10, 0, 2, 99);
	uint16_t want = net_chksum_tcp(flat, src, dst, sizeof(data));

	/* two-node chains with even and odd seams must match the flat sum */
	for (int split = 1; split < (int)sizeof(data); split += 3) {
		struct nbuf *a = nbuf_alloc(0, split);
		struct nbuf *b = nbuf_alloc(0, sizeof(data) - split);

		memcpy(nbuf_put(a, split), data, split);
		memcpy(nbuf_put(b, sizeof(data) - split), data + split, sizeof(data) - split);
		nbuf_cat(a, b);
		TEST_ASSERT_EQ(net_chksum_tcp(a, src, dst, sizeof(data)), want,
			       "chained checksum differs from flat");
		nbuf_free(a);
	}

	/* three nodes with two seams */
	struct nbuf *x = nbuf_alloc(0, 3);
	struct nbuf *y = nbuf_alloc(0, 8);
	struct nbuf *z = nbuf_alloc(0, 10);

	memcpy(nbuf_put(x, 3), data, 3);
	memcpy(nbuf_put(y, 8), data + 3, 8);
	memcpy(nbuf_put(z, 10), data + 11, 10);
	nbuf_cat(x, y);
	nbuf_cat(x, z);
	TEST_ASSERT_EQ(net_chksum_tcp(x, src, dst, sizeof(data)), want,
		       "three-node checksum differs from flat");
	nbuf_free(x);
	nbuf_free(flat);
	printk("  nbuf chained checksum OK\n");
}

/* ---- byte order --------------------------------------------------------- */

static void test_byteorder(void)
{
	TEST_ASSERT_EQ(net_htons(0x1234), 0x3412, "net_htons");
	TEST_ASSERT_EQ(net_ntohs(0x3412), 0x1234, "net_ntohs");
	TEST_ASSERT_EQ(net_htonl(0x12345678), 0x78563412, "net_htonl");
	TEST_ASSERT_EQ(net_ntohl(0x78563412), 0x12345678, "net_ntohl");

	uint32_t ip = NET_MAKE_IP(10, 0, 2, 15);
	TEST_ASSERT_EQ(NET_IP4_OCTET0(ip), 10, "octet0");
	TEST_ASSERT_EQ(NET_IP4_OCTET1(ip), 0, "octet1");
	TEST_ASSERT_EQ(NET_IP4_OCTET2(ip), 2, "octet2");
	TEST_ASSERT_EQ(NET_IP4_OCTET3(ip), 15, "octet3");
	printk("  byte-order helpers OK\n");
}

/* ---- IPv4 address parsing ------------------------------------------------ */

static void test_ipv4_parse(void)
{
	uint32_t ip = 0;

	TEST_ASSERT_TRUE(ipv4_parse("192.168.50.7", &ip), "valid address rejected");
	TEST_ASSERT_EQ(ip, (long)NET_MAKE_IP(192, 168, 50, 7), "parsed value wrong");

	TEST_ASSERT_TRUE(ipv4_parse("0.0.0.0", &ip), "all-zero rejected");
	TEST_ASSERT_EQ(ip, 0L, "all-zero value wrong");
	TEST_ASSERT_TRUE(ipv4_parse("255.255.255.255", &ip), "all-ones rejected");

	TEST_ASSERT_FALSE(ipv4_parse("192.168.50.256", &ip), "octet > 255 accepted");
	TEST_ASSERT_FALSE(ipv4_parse("192.168.50", &ip), "three octets accepted");
	TEST_ASSERT_FALSE(ipv4_parse("192.168.50.7.9", &ip), "five octets accepted");
	TEST_ASSERT_FALSE(ipv4_parse("192.168..7", &ip), "empty octet accepted");
	TEST_ASSERT_FALSE(ipv4_parse("a.b.c.d", &ip), "garbage accepted");
	TEST_ASSERT_FALSE(ipv4_parse("", &ip), "empty string accepted");
	printk("  ipv4_parse OK\n");
}

/* ---- net_if routing ----------------------------------------------------- */

static struct device fake_dev;
static struct net_if fake_if;

static void test_net_if_route(void)
{
	/* Fake device: plain zeroed struct device with no ops (only
	 * routing/broadcast logic is exercised here; the stack-side
	 * net_dev is embedded in the net_if). */
	memset(&fake_dev, 0, sizeof(fake_dev));

	/* Any pre-existing interface (e.g. a live e1000), captured
	 * BEFORE the fake joins the list: it is quarantined (set down)
	 * for the off-subnet cases below, where its configured gateway
	 * would legitimately serve the route.  NULL on NIC-less boards
	 * -- set_up/down are no-ops then. */
	struct net_if *real_if = net_if_first();

	/* First registered interface becomes the default automatically. */
	TEST_ASSERT_NULL(net_if_get_by_dev(&fake_dev), "no iface bound yet");
	net_if_add(&fake_if, &fake_dev, NULL, NULL, NET_MAKE_IP(192, 168, 50, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	TEST_ASSERT_NOT_NULL(net_if_get_by_dev(&fake_dev), "bound iface not found");
	TEST_ASSERT_EQ(net_if_get_by_dev(&fake_dev), (long)&fake_if, "wrong iface found");

	net_if_set_up(&fake_if);

	/* On-subnet destination routes to our only interface, and the
	 * next hop for ARP is the destination itself. */
	struct net_if *r = ipv4_route(NET_MAKE_IP(192, 168, 50, 77));
	TEST_ASSERT_NOT_NULL(r, "no route to on-subnet dst");
	TEST_ASSERT_EQ(r, (long)&fake_if, "on-subnet dst routed elsewhere");
	TEST_ASSERT_EQ(ipv4_nexthop(&fake_if, NET_MAKE_IP(192, 168, 50, 77)),
		       (long)NET_MAKE_IP(192, 168, 50, 77), "on-subnet nexthop not the dst");

	/* Quarantine the pre-existing interface for the off-subnet
	 * cases: the fake interface must own the routing table alone
	 * for the assertions below. */
	net_if_set_down(real_if);

	/* Off-subnet needs a gateway: without one there is no route
	 * (ARPing the unreachable remote would hang forever). */
	r = ipv4_route(NET_MAKE_IP(8, 8, 8, 8));
	TEST_ASSERT_NULL(r, "off-subnet routed without a gateway");

	/* With a gateway set: off-subnet routes through this interface
	 * and the next hop for ARP is the gateway, not the remote. */
	fake_if.gw = NET_MAKE_IP(192, 168, 50, 254);
	r = ipv4_route(NET_MAKE_IP(8, 8, 8, 8));
	TEST_ASSERT_NOT_NULL(r, "no off-subnet route via gateway");
	TEST_ASSERT_EQ(r, (long)&fake_if, "off-subnet routed elsewhere");
	TEST_ASSERT_EQ(ipv4_nexthop(&fake_if, NET_MAKE_IP(8, 8, 8, 8)),
		       (long)NET_MAKE_IP(192, 168, 50, 254), "off-subnet nexthop not the gw");
	fake_if.gw = 0;

	net_if_set_up(real_if);

	/* Directed broadcast for our subnet. */
	TEST_ASSERT_TRUE(ipv4_is_broadcast(&fake_if, NET_MAKE_IP(192, 168, 50, 255)),
			 "subnet broadcast not recognized");
	TEST_ASSERT_TRUE(ipv4_is_broadcast(&fake_if, 0xFFFFFFFFu),
			 "255.255.255.255 not recognized");
	TEST_ASSERT_FALSE(ipv4_is_broadcast(&fake_if, NET_MAKE_IP(192, 168, 50, 1)),
			  "own address misdetected as broadcast");

	/* Down interfaces must not be used for routing.  With both the
	 * real (default) interface and our fake up, the fake is down so
	 * off-subnet traffic must NOT route to it. */
	net_if_set_down(&fake_if);
	r = ipv4_route(NET_MAKE_IP(192, 168, 50, 77));
	TEST_ASSERT_NE(r, (long)&fake_if, "routed via down iface");
	net_if_set_up(&fake_if);

	/* Teardown: remove the fake entries so the echo test below (and
	 * any later suites) see only the real e1000 interface. */
	net_if_remove(&fake_if);
	printk("  net_if route/broadcast OK\n");
}

/* ---- Raw-IP fake interface: IPv4 input validation, ICMP, UDP ------------- */

static struct device ip_fake_dev;
static struct net_if ip_fake_if;
static struct nbuf *ip_tx_capture;
static uint32_t ip_tx_count;

static net_err_t ip_fake_output(struct net_if *iface, struct nbuf *nb, uint32_t dst_ip)
{
	(void)iface;
	(void)dst_ip;
	if (ip_tx_capture != NULL)
		nbuf_free(ip_tx_capture);
	nbuf_ref(nb);
	ip_tx_capture = nb;
	ip_tx_count++;
	nbuf_free(nb);
	return NET_ERR_OK;
}

static void ip_fake_setup(uint32_t our_ip)
{
	memset(&ip_fake_dev, 0, sizeof(ip_fake_dev));
	net_if_add(&ip_fake_if, &ip_fake_dev, NULL, NULL, our_ip, NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&ip_fake_if);
	ip_fake_if.link_flags = 0;
	ip_fake_if.output = ip_fake_output;
}

static void ip_fake_teardown(void)
{
	if (ip_tx_capture != NULL) {
		nbuf_free(ip_tx_capture);
		ip_tx_capture = NULL;
	}
	net_if_remove(&ip_fake_if);
}

/* Build one IPv4 packet around @p l4 and feed it to ipv4_input() on
 * the fake interface under the net lock.  @p break_checksum flips
 * one header-checksum bit to forge corruption. */
static void ip_inject(uint32_t src, uint32_t dst, uint8_t proto, const void *l4, uint16_t l4_len,
		      bool break_checksum)
{
	uint16_t ip_len = (uint16_t)(IPv4_HDR_LEN + l4_len);
	struct nbuf *nb = nbuf_alloc(0, ip_len);
	TEST_ASSERT_NOT_NULL(nb, "inject nbuf_alloc failed");

	struct ipv4_hdr *ip = nbuf_put(nb, IPv4_HDR_LEN);
	ip->ver_ihl = (4u << 4) | 5u;
	ip->tos = 0;
	ip->tot_len = net_htons(ip_len);
	ip->id = 0;
	ip->frag_off = 0;
	ip->ttl = 64;
	ip->proto = proto;
	ip->chksum = 0;
	ip->src = src;
	ip->dst = dst;
	ip->chksum = net_chksum_ip(ip, IPv4_HDR_LEN);
	if (break_checksum)
		ip->chksum ^= 0x5555u;
	if (l4_len > 0)
		memcpy(nbuf_put(nb, l4_len), l4, l4_len);

	net_lock();
	ipv4_input(nb, &ip_fake_if);
	net_unlock();
}

static void test_ipv4_input_negative(void)
{
	ip_fake_setup(NET_MAKE_IP(192, 168, 77, 1));
	uint32_t peer = NET_MAKE_IP(192, 168, 77, 7);
	uint8_t junk[4] = {0xDE, 0xAD, 0xBE, 0xEF};
	uint32_t saved = ip_tx_count;

	/* Corrupted header checksum: dropped silently (no ICMP, no
	 * crash). */
	ip_inject(peer, NET_MAKE_IP(192, 168, 77, 1), 200, junk, sizeof(junk), true);
	TEST_ASSERT_EQ(ip_tx_count, saved, "corrupt checksum got a response");

	/* Unknown transport protocol: answered with ICMP destination
	 * unreachable (code 2, protocol unreachable). */
	ip_inject(peer, NET_MAKE_IP(192, 168, 77, 1), 200, junk, sizeof(junk), false);
	TEST_ASSERT_EQ(ip_tx_count, saved + 1, "unknown proto not answered");
	if (ip_tx_capture != NULL) {
		struct ipv4_hdr *ip = nbuf_data(ip_tx_capture, 0);
		TEST_ASSERT_EQ(ip->proto, (long)IPv4_PROTO_ICMP, "reply not ICMP");
		struct icmp_hdr *icmp = nbuf_data(ip_tx_capture, IPv4_HDR_LEN);
		TEST_ASSERT_NOT_NULL(icmp, "reply too short for ICMP header");
		if (icmp != NULL)
			TEST_ASSERT_EQ(icmp->type, (long)ICMP_TYPE_DST_UNREACH,
				       "reply not dst-unreach");
	}

	ip_fake_teardown();
	printk("  ipv4 input validation OK\n");
}

static void test_icmp_echo(void)
{
	ip_fake_setup(NET_MAKE_IP(192, 168, 77, 1));
	uint32_t peer = NET_MAKE_IP(192, 168, 77, 7);

	/* Echo request: id 0x1234, seq 7, 4-byte payload. */
	uint8_t req[ICMP_ECHO_HDR_LEN + 4];
	struct icmp_echo_hdr *echo = (struct icmp_echo_hdr *)req;

	echo->type = 8; /* echo request */
	echo->code = 0;
	echo->chksum = 0;
	echo->id = net_htons(0x1234);
	echo->seq = net_htons(7);
	memcpy(req + ICMP_ECHO_HDR_LEN, "ping", 4);
	echo->chksum = net_chksum(req, sizeof(req));

	ip_inject(peer, NET_MAKE_IP(192, 168, 77, 1), IPv4_PROTO_ICMP, req, sizeof(req), false);

	TEST_ASSERT_NOT_NULL(ip_tx_capture, "no echo reply emitted");
	if (ip_tx_capture != NULL) {
		struct ipv4_hdr *ip = nbuf_data(ip_tx_capture, 0);
		TEST_ASSERT_EQ(ip->proto, (long)IPv4_PROTO_ICMP, "reply not ICMP");
		struct icmp_echo_hdr *rep = nbuf_data(ip_tx_capture, IPv4_HDR_LEN);
		TEST_ASSERT_NOT_NULL(rep, "reply too short");
		if (rep != NULL) {
			TEST_ASSERT_EQ(rep->type, (long)ICMP_TYPE_ECHO_REPLY,
				       "reply type not echo-reply");
			TEST_ASSERT_EQ(net_ntohs(rep->id), 0x1234, "reply id mismatch");
			TEST_ASSERT_EQ(net_ntohs(rep->seq), 7, "reply seq mismatch");
			TEST_ASSERT_EQ(
				memcmp(nbuf_data(ip_tx_capture,
						 (uint16_t)(IPv4_HDR_LEN + ICMP_ECHO_HDR_LEN)),
				       "ping", 4),
				0, "reply payload mismatch");
		}
	}

	ip_fake_teardown();
	printk("  icmp echo reply OK\n");
}

static volatile bool udp_got;
static char udp_rxbuf[16];
static uint16_t udp_rxlen;
static uint32_t udp_rx_src;
static uint16_t udp_rx_port;

static void udp_unit_recv(void *arg, struct udp_sock *sock, struct nbuf *nb, uint32_t src_ip,
			  uint16_t src_port)
{
	(void)arg;
	(void)sock;
	size_t n = nb->len;

	if (n > sizeof(udp_rxbuf))
		n = sizeof(udp_rxbuf);
	memcpy(udp_rxbuf, nb->payload, n);
	udp_rxlen = (uint16_t)n;
	udp_rx_src = src_ip;
	udp_rx_port = src_port;
	udp_got = true;
	nbuf_free(nb);
}

static void test_udp_demux(void)
{
	ip_fake_setup(NET_MAKE_IP(192, 168, 77, 1));
	uint32_t peer = NET_MAKE_IP(192, 168, 77, 7);

	struct udp_sock *sock = udp_new();
	TEST_ASSERT_NOT_NULL(sock, "udp_new failed");
	TEST_ASSERT_EQ(udp_bind(sock, NET_MAKE_IP(192, 168, 77, 1), 7777), NET_ERR_OK,
		       "udp_bind failed");
	udp_recv(sock, udp_unit_recv, NULL);

	/* Datagram for our port: delivered with sender and payload. */
	uint8_t dg[UDP_HDR_LEN + 7];
	struct udp_hdr *udp = (struct udp_hdr *)dg;

	udp->src_port = net_htons(5555);
	udp->dst_port = net_htons(7777);
	udp->len = net_htons(sizeof(dg));
	udp->chksum = 0; /* none: legal on IPv4 */
	memcpy(dg + UDP_HDR_LEN, "udp-ok", 7);

	udp_got = false;
	ip_inject(peer, NET_MAKE_IP(192, 168, 77, 1), IPv4_PROTO_UDP, dg, sizeof(dg), false);
	TEST_ASSERT_TRUE(udp_got, "datagram not delivered");
	TEST_ASSERT_EQ(udp_rxlen, 7, "payload length wrong");
	TEST_ASSERT_EQ(memcmp(udp_rxbuf, "udp-ok", 7), 0, "payload mismatch (truncated)");
	TEST_ASSERT_EQ(udp_rx_src, (long)peer, "source ip not passed");
	TEST_ASSERT_EQ(udp_rx_port, 5555, "source port not passed");

	/* Datagram for an unbound port: dropped silently. */
	udp->dst_port = net_htons(9999);
	udp_got = false;
	ip_inject(peer, NET_MAKE_IP(192, 168, 77, 1), IPv4_PROTO_UDP, dg, sizeof(dg), false);
	TEST_ASSERT_FALSE(udp_got, "unbound port delivered");

	udp_remove(sock);
	ip_fake_teardown();
	printk("  udp demux OK\n");
}

/* Bind policy and demux specificity: udp_bind keeps one socket per
 * port (a specific bind conflicts with an existing wildcard and
 * vice versa), so a same-port second bind is refused with USE --
 * and delivery prefers the exact-IP socket over anything looser
 * the day the policy relaxes (the demux ranks matches; the test
 * pins what is reachable today). */
static bool udp_flag_wild;
static bool udp_flag_conn;

static void udp_flag_recv(void *arg, struct udp_sock *udp, struct nbuf *nb, uint32_t src_ip,
			  uint16_t src_port)
{
	(void)udp;
	(void)src_ip;
	(void)src_port;
	*(bool *)arg = true;
	nbuf_free(nb);
}

static void test_udp_demux_specificity(void)
{
	ip_fake_setup(NET_MAKE_IP(192, 168, 77, 1));
	uint32_t peer = NET_MAKE_IP(192, 168, 77, 7);

	/* Wildcard bind first. */
	struct udp_sock *wild = udp_new();

	TEST_ASSERT_NOT_NULL(wild, "wild udp_new failed");
	TEST_ASSERT_EQ(udp_bind(wild, 0, 7777), NET_ERR_OK, "wild udp_bind failed");
	udp_recv(wild, udp_flag_recv, &udp_flag_wild);

	/* One socket per port: specific and wildcard binds conflict. */
	struct udp_sock *conn = udp_new();

	TEST_ASSERT_NOT_NULL(conn, "conn udp_new failed");
	TEST_ASSERT_EQ(udp_bind(conn, NET_MAKE_IP(192, 168, 77, 1), 7777), (long)NET_ERR_USE,
		       "same-port specific bind accepted");
	TEST_ASSERT_EQ(udp_bind(conn, 0, 7777), (long)NET_ERR_USE,
		       "same-port wildcard bind accepted");

	/* A connected socket on its own port: only datagrams from its
	 * peer reach it -- a foreign sender's datagram to the same
	 * (ip, port) is refused by the connected filter. */
	TEST_ASSERT_EQ(udp_bind(conn, 0, 7788), NET_ERR_OK, "conn udp_bind(7788) failed");
	TEST_ASSERT_EQ(udp_connect(conn, peer, 5555), NET_ERR_OK, "udp_connect failed");
	udp_recv(conn, udp_flag_recv, &udp_flag_conn);

	uint8_t dg[UDP_HDR_LEN + 4];
	struct udp_hdr *udp = (struct udp_hdr *)dg;

	udp->src_port = net_htons(5555);
	udp->dst_port = net_htons(7788);
	udp->len = net_htons(sizeof(dg));
	udp->chksum = 0;
	memcpy(dg + UDP_HDR_LEN, "dem", 4);

	udp_flag_wild = udp_flag_conn = false;
	ip_inject(peer, NET_MAKE_IP(192, 168, 77, 1), IPv4_PROTO_UDP, dg, sizeof(dg), false);
	TEST_ASSERT_TRUE(udp_flag_conn, "connected socket missed its datagram");
	TEST_ASSERT_FALSE(udp_flag_wild, "wrong-port socket took the datagram");

	uint32_t other = NET_MAKE_IP(192, 168, 77, 8);

	udp_flag_wild = udp_flag_conn = false;
	ip_inject(other, NET_MAKE_IP(192, 168, 77, 1), IPv4_PROTO_UDP, dg, sizeof(dg), false);
	TEST_ASSERT_FALSE(udp_flag_conn, "connected socket took a foreign datagram");

	udp_remove(wild);
	udp_remove(conn);
	ip_fake_teardown();
	printk("  udp demux specificity OK\n");
}

/* DNS QNAME bounds: a name whose encoding cannot fit the query
 * buffer is rejected up front (regression: the encoder used to
 * write past dns_tx, smashing dns_rx and everything after it). */
static void test_dns_qname_bound(void)
{
#ifdef CONFIG_DNS
	/* Four maximal (63-byte) labels: legal RFC 1035 length, far
	 * beyond the query buffer's 96-byte budget. */
	char name[4 * 63 + 4];
	int off = 0;

	for (int i = 0; i < 4; i++) {
		for (int j = 0; j < 63; j++) {
			name[off] = (char)('a' + (off % 26));
			off++;
		}
		name[off++] = '.';
	}
	name[off - 1] = '\0'; /* drop the trailing dot */

	uint32_t ip = 0xdeadbeef;

	TEST_ASSERT_TRUE(eas_dns_resolve(name, &ip) != 0, "oversized qname accepted");
	/* The literal path shares the corrupted buffer space in the
	 * regression scenario -- it must still work. */
	TEST_ASSERT_EQ(eas_dns_resolve("192.168.50.7", &ip), 0, "literal resolve broken");
	TEST_ASSERT_EQ(ip, (long)NET_MAKE_IP(192, 168, 50, 7), "literal resolve value wrong");
	printk("  dns qname bound OK\n");
#endif
}

/* ---- ARP resolve flow (Ethernet-level fake interface) -------------------- */

static struct device arp_fake_dev;
static struct net_if arp_fake_if;
static struct nbuf *arp_tx_capture; /* complete Ethernet frames */
static uint32_t arp_tx_count;

static net_err_t arp_fake_dev_output(const struct device *dev, const void *buf, size_t len)
{
	(void)dev;
	struct nbuf *nb = nbuf_alloc(0, (uint16_t)len);

	if (nb == NULL)
		return NET_ERR_MEM;
	memcpy(nbuf_put(nb, (uint16_t)len), buf, len);
	if (arp_tx_capture != NULL)
		nbuf_free(arp_tx_capture);
	arp_tx_capture = nb;
	arp_tx_count++;
	return NET_ERR_OK;
}

/* ARP policy helpers/tests: refresh-on-use, pending lifetime,
 * third-party learning filter, nexthop guard. */
static void arp_policy_feed(uint8_t opcode, const uint8_t *smac, uint32_t sip, uint32_t dip)
{
	uint8_t frame[ETH_HDR_LEN + sizeof(struct etharp_hdr)];
	struct eth_hdr *eth = (struct eth_hdr *)frame;
	struct etharp_hdr *arp = (struct etharp_hdr *)(frame + ETH_HDR_LEN);

	memset(frame, 0, sizeof(frame));
	memset(eth->dst, 0xFF, ETH_ADDR_LEN);
	memcpy(eth->src, smac, ETH_ADDR_LEN);
	eth->type = net_htons(ETH_TYPE_ARP);
	arp->hwtype = net_htons(ARP_HW_ETHERNET);
	arp->proto = net_htons(ETH_TYPE_IPv4);
	arp->hwlen = ETH_ADDR_LEN;
	arp->protolen = 4;
	arp->opcode = net_htons(opcode);
	memcpy(arp->shwaddr, smac, ETH_ADDR_LEN);
	arp->sipaddr = sip;
	arp->dipaddr = dip;

	struct nbuf *rx = nbuf_alloc(0, sizeof(frame));

	TEST_ASSERT_NOT_NULL(rx, "policy feed nbuf_alloc failed");
	memcpy(nbuf_put(rx, sizeof(frame)), frame, sizeof(frame));
	net_lock();
	net_ethernet_in(rx, &arp_fake_if);
	net_unlock();
}

static void test_arp_policy(void)
{
	memset(&arp_fake_dev, 0, sizeof(arp_fake_dev));
	net_if_add(&arp_fake_if, &arp_fake_dev, NULL, NULL, NET_MAKE_IP(192, 168, 88, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&arp_fake_if);
	arp_fake_if.link_flags |= NET_IF_FLAG_ETHERNET;
	uint8_t our_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x01};

	memset(arp_fake_if.hwaddr, 0, sizeof(arp_fake_if.hwaddr));
	memcpy(arp_fake_if.hwaddr, our_mac, ETH_ADDR_LEN);
	arp_fake_if.hwaddr_len = NET_IF_MAC_LEN;
	arp_fake_if.mtu = 1500;
	arp_fake_if.output = arp_output;
	arp_fake_if.dev_output = arp_fake_dev_output;

	uint32_t peer_ip = NET_MAKE_IP(192, 168, 88, 7);
	uint8_t peer_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x07};
	uint8_t mac[ETH_ADDR_LEN];

	/* Resolve the peer once through the request/reply cycle. */
	struct nbuf *pkt = nbuf_alloc(NET_NBUF_HEADROOM, 4);

	TEST_ASSERT_NOT_NULL(pkt, "policy nbuf_alloc failed");
	memcpy(nbuf_put(pkt, 4), "TEST", 4);
	TEST_ASSERT_EQ(arp_output(&arp_fake_if, pkt, peer_ip), (long)NET_ERR_OK,
		       "policy arp_output failed");
	arp_policy_feed(ARP_REPLY, peer_mac, peer_ip, NET_MAKE_IP(192, 168, 88, 1));
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, peer_ip, mac), "policy resolve failed");

	/* Refresh on use: age almost to expiry, look the entry up
	 * (rewinding the clock), age almost to expiry again -- the
	 * entry survives; without the refresh it would expire inside
	 * the second window. */
	net_lock();
	for (int i = 0; i < CONFIG_ARP_MAX_AGE - 1; i++)
		arp_tmr();
	net_unlock();
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, peer_ip, mac), "entry expired before refresh");
	net_lock();
	for (int i = 0; i < CONFIG_ARP_MAX_AGE - 1; i++)
		arp_tmr();
	net_unlock();
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, peer_ip, mac),
			 "refresh on use did not rewind aging");

	/* Third-party chatter: a stranger probing someone else is NOT
	 * learned; the same stranger probing US is. */
	uint32_t stranger_ip = NET_MAKE_IP(192, 168, 88, 42);
	uint8_t stranger_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x42};

	arp_policy_feed(ARP_REQUEST, stranger_mac, stranger_ip, NET_MAKE_IP(192, 168, 88, 77));
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_FALSE(arp_lookup(&arp_fake_if, stranger_ip, mac),
			  "third-party chatter was learned");
	arp_policy_feed(ARP_REQUEST, stranger_mac, stranger_ip, NET_MAKE_IP(192, 168, 88, 1));
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, stranger_ip, mac),
			 "request aimed at us was not learned");

	/* Pending lifetime honors ARP_PENDING_TIMEOUT: after the
	 * timeout the entry dies with its queue, and the next send
	 * for the address starts a FRESH request (a lingering entry
	 * would only queue the packet, emitting nothing). */
	uint32_t ghost_ip = NET_MAKE_IP(192, 168, 88, 9);
	struct nbuf *p1 = nbuf_alloc(NET_NBUF_HEADROOM, 4);

	TEST_ASSERT_NOT_NULL(p1, "pending p1 nbuf_alloc failed");
	memcpy(nbuf_put(p1, 4), "TEST", 4);
	TEST_ASSERT_EQ(arp_output(&arp_fake_if, p1, ghost_ip), (long)NET_ERR_OK,
		       "pending arp_output failed");
	net_lock();
	for (int i = 0; i < CONFIG_ARP_PENDING_TIMEOUT + 1; i++)
		arp_tmr();
	net_unlock();
	struct nbuf *p2 = nbuf_alloc(NET_NBUF_HEADROOM, 4);

	TEST_ASSERT_NOT_NULL(p2, "pending p2 nbuf_alloc failed");
	memcpy(nbuf_put(p2, 4), "TEST", 4);
	uint32_t saved = arp_tx_count;

	TEST_ASSERT_EQ(arp_output(&arp_fake_if, p2, ghost_ip), (long)NET_ERR_OK,
		       "post-timeout arp_output failed");
	TEST_ASSERT_EQ(arp_tx_count, saved + 1,
		       "expired pending did not restart with a fresh request");

	/* Off-subnet with no gateway: refused before any request goes
	 * out (0.0.0.0 is not a resolvable target). */
	struct nbuf *nb0 = nbuf_alloc(NET_NBUF_HEADROOM, 4);

	TEST_ASSERT_NOT_NULL(nb0, "nexthop nbuf_alloc failed");
	memcpy(nbuf_put(nb0, 4), "TEST", 4);
	TEST_ASSERT_EQ(arp_output(&arp_fake_if, nb0, NET_MAKE_IP(10, 0, 0, 5)), (long)NET_ERR_RTE,
		       "nexthop-less send not refused");
	nbuf_free(nb0);

	/* Leave the table clean. */
	net_lock();
	for (int i = 0; i < CONFIG_ARP_MAX_AGE + 2; i++)
		arp_tmr();
	net_unlock();
	if (arp_tx_capture != NULL) {
		nbuf_free(arp_tx_capture);
		arp_tx_capture = NULL;
	}
	net_if_remove(&arp_fake_if);
	printk("  arp policy OK\n");
}

/* A full table must not evict live entries for a passing request
 * aimed at us: learning takes free slots only (regression: the
 * oldest-STABLE eviction let a chatty peer churn the whole table,
 * gateway included, one request per packet). */
static void test_arp_no_evict_when_full(void)
{
	memset(&arp_fake_dev, 0, sizeof(arp_fake_dev));
	net_if_add(&arp_fake_if, &arp_fake_dev, NULL, NULL, NET_MAKE_IP(192, 168, 88, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&arp_fake_if);
	arp_fake_if.link_flags |= NET_IF_FLAG_ETHERNET;
	uint8_t our_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x01};

	memset(arp_fake_if.hwaddr, 0, sizeof(arp_fake_if.hwaddr));
	memcpy(arp_fake_if.hwaddr, our_mac, ETH_ADDR_LEN);
	arp_fake_if.hwaddr_len = NET_IF_MAC_LEN;
	arp_fake_if.mtu = 1500;
	arp_fake_if.output = arp_output;
	arp_fake_if.dev_output = arp_fake_dev_output;

	uint8_t mac[ETH_ADDR_LEN];

	/* Learn one entry per table slot: each request aimed at us. */
	for (int i = 0; i < CONFIG_ARP_TABLE_SIZE; i++) {
		uint32_t ip = NET_MAKE_IP(192, 168, 88, 100 + i);
		uint8_t smac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, (uint8_t)(100 + i)};

		arp_policy_feed(ARP_REQUEST, smac, ip, NET_MAKE_IP(192, 168, 88, 1));
		memset(mac, 0, sizeof(mac));
		TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, ip, mac), "table entry not learned");
	}

	/* Table full: one more request aimed at us is NOT learned, and
	 * the entries already held -- the first one stands in for the
	 * gateway -- all survive. */
	uint32_t outsider = NET_MAKE_IP(192, 168, 88, 200);
	uint8_t outsider_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0xC8};

	arp_policy_feed(ARP_REQUEST, outsider_mac, outsider, NET_MAKE_IP(192, 168, 88, 1));
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_FALSE(arp_lookup(&arp_fake_if, outsider, mac),
			  "full table learned a new entry");
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, NET_MAKE_IP(192, 168, 88, 100), mac),
			 "full table evicted a live entry");

	/* Leave the table clean. */
	net_lock();
	for (int i = 0; i < CONFIG_ARP_MAX_AGE + 2; i++)
		arp_tmr();
	net_unlock();
	if (arp_tx_capture != NULL) {
		nbuf_free(arp_tx_capture);
		arp_tx_capture = NULL;
	}
	net_if_remove(&arp_fake_if);
	printk("  arp no-evict-when-full OK\n");
}

static void test_arp_resolve(void)
{
	memset(&arp_fake_dev, 0, sizeof(arp_fake_dev));
	net_if_add(&arp_fake_if, &arp_fake_dev, NULL, NULL, NET_MAKE_IP(192, 168, 88, 1),
		   NET_MAKE_IP(255, 255, 255, 0), 0);
	net_if_set_up(&arp_fake_if);

	/* Ethernet link layer on the fake interface. */
	arp_fake_if.link_flags |= NET_IF_FLAG_ETHERNET;
	uint8_t our_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x01};

	memset(arp_fake_if.hwaddr, 0, sizeof(arp_fake_if.hwaddr));
	memcpy(arp_fake_if.hwaddr, our_mac, ETH_ADDR_LEN);
	arp_fake_if.hwaddr_len = NET_IF_MAC_LEN;
	arp_fake_if.mtu = 1500;
	arp_fake_if.output = arp_output;
	arp_fake_if.dev_output = arp_fake_dev_output;

	uint32_t peer_ip = NET_MAKE_IP(192, 168, 88, 7);
	uint8_t peer_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x07};
	uint8_t mac[ETH_ADDR_LEN];

	/* Cache miss: no mapping yet. */
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_FALSE(arp_lookup(&arp_fake_if, peer_ip, mac), "lookup hit an empty cache");

	/* Sending through ARP: the packet parks on the pending queue and
	 * a broadcast request goes out.  Real TX packets carry
	 * NET_NBUF_HEADROOM so the flush can push the Ethernet header. */
	struct nbuf *pkt = nbuf_alloc(NET_NBUF_HEADROOM, 4);
	TEST_ASSERT_NOT_NULL(pkt, "pending nbuf_alloc failed");
	memcpy(nbuf_put(pkt, 4), "TEST", 4);

	uint32_t saved = arp_tx_count;
	TEST_ASSERT_EQ(arp_output(&arp_fake_if, pkt, peer_ip), NET_ERR_OK, "arp_output failed");
	TEST_ASSERT_EQ(arp_tx_count, saved + 1, "no arp request emitted");
	TEST_ASSERT_NOT_NULL(arp_tx_capture, "arp request not captured");
	if (arp_tx_capture != NULL) {
		struct eth_hdr *eth = nbuf_data(arp_tx_capture, 0);
		TEST_ASSERT_EQ(net_ntohs(eth->type), (long)ETH_TYPE_ARP, "request not ARP");
		struct etharp_hdr *req = nbuf_data(arp_tx_capture, ETH_HDR_LEN);
		TEST_ASSERT_NOT_NULL(req, "request too short");
		if (req != NULL) {
			TEST_ASSERT_EQ(net_ntohs(req->opcode), (long)ARP_REQUEST,
				       "emitted frame not a request");
			TEST_ASSERT_EQ(req->dipaddr, (long)peer_ip, "request target ip wrong");
		}
	}

	/* Still unresolved: the mapping must not appear before the
	 * reply. */
	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_FALSE(arp_lookup(&arp_fake_if, peer_ip, mac), "pending entry counted stable");

	/* Reply: the entry flips STABLE and the parked packet goes out
	 * as a complete Ethernet frame. */
	uint8_t frame[ETH_HDR_LEN + sizeof(struct etharp_hdr)];
	struct eth_hdr *eth = (struct eth_hdr *)frame;
	struct etharp_hdr *rep = (struct etharp_hdr *)(frame + ETH_HDR_LEN);

	memset(frame, 0, sizeof(frame));
	memcpy(eth->dst, our_mac, ETH_ADDR_LEN);
	memcpy(eth->src, peer_mac, ETH_ADDR_LEN);
	eth->type = net_htons(ETH_TYPE_ARP);
	rep->hwtype = net_htons(ARP_HW_ETHERNET);
	rep->proto = net_htons(ETH_TYPE_IPv4);
	rep->hwlen = ETH_ADDR_LEN;
	rep->protolen = 4;
	rep->opcode = net_htons(ARP_REPLY);
	memcpy(rep->shwaddr, peer_mac, ETH_ADDR_LEN);
	rep->sipaddr = peer_ip;
	memcpy(rep->dhwaddr, our_mac, ETH_ADDR_LEN);
	rep->dipaddr = NET_MAKE_IP(192, 168, 88, 1);

	struct nbuf *rx = nbuf_alloc(0, sizeof(frame));
	TEST_ASSERT_NOT_NULL(rx, "reply nbuf_alloc failed");
	memcpy(nbuf_put(rx, sizeof(frame)), frame, sizeof(frame));

	saved = arp_tx_count;
	net_lock();
	net_ethernet_in(rx, &arp_fake_if);
	net_unlock();

	TEST_ASSERT_EQ(arp_tx_count, saved + 1, "pending packet not flushed");
	if (arp_tx_capture != NULL) {
		struct eth_hdr *out = nbuf_data(arp_tx_capture, 0);
		TEST_ASSERT_EQ(net_ntohs(out->type), (long)ETH_TYPE_IPv4, "flushed frame not IPv4");
		TEST_ASSERT_EQ(memcmp(out->dst, peer_mac, ETH_ADDR_LEN), 0,
			       "flushed frame not to the resolved mac");
		TEST_ASSERT_EQ(memcmp(nbuf_data(arp_tx_capture, ETH_HDR_LEN), "TEST", 4), 0,
			       "flushed payload wrong");
	}

	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, peer_ip, mac), "stable entry not found");
	TEST_ASSERT_EQ(memcmp(mac, peer_mac, ETH_ADDR_LEN), 0, "resolved mac wrong");

	/* Expiry regression: age the entry out, then send again.  The
	 * expired slot must not swallow the packet onto a queue
	 * nothing drains -- a fresh request goes out, the reply
	 * resolves it, the packet flushes. */
	net_lock();
	for (int i = 0; i < CONFIG_ARP_MAX_AGE + 2; i++)
		arp_tmr();
	net_unlock();

	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_FALSE(arp_lookup(&arp_fake_if, peer_ip, mac), "aged-out entry still found");

	struct nbuf *pkt2 = nbuf_alloc(NET_NBUF_HEADROOM, 4);

	TEST_ASSERT_NOT_NULL(pkt2, "post-expiry nbuf_alloc failed");
	memcpy(nbuf_put(pkt2, 4), "TEST", 4);

	saved = arp_tx_count;
	TEST_ASSERT_EQ(arp_output(&arp_fake_if, pkt2, peer_ip), NET_ERR_OK,
		       "post-expiry arp_output failed");
	TEST_ASSERT_EQ(arp_tx_count, saved + 1, "post-expiry request not emitted");

	struct nbuf *rx2 = nbuf_alloc(0, sizeof(frame));

	TEST_ASSERT_NOT_NULL(rx2, "post-expiry reply nbuf_alloc failed");
	memcpy(nbuf_put(rx2, sizeof(frame)), frame, sizeof(frame));

	saved = arp_tx_count;
	net_lock();
	net_ethernet_in(rx2, &arp_fake_if);
	net_unlock();
	TEST_ASSERT_EQ(arp_tx_count, saved + 1, "post-expiry packet not flushed");

	memset(mac, 0, sizeof(mac));
	TEST_ASSERT_TRUE(arp_lookup(&arp_fake_if, peer_ip, mac), "re-resolved entry not found");

	/* Leave the table clean: age the fake entry out, so a re-run
	 * of the suite within ARP_MAX_AGE does not start from a stale
	 * STABLE leftover (the fake interface lives at a static
	 * address, so its key repeats across runs and used to fail
	 * the empty-cache assertions above). */
	net_lock();
	for (int i = 0; i < CONFIG_ARP_MAX_AGE + 2; i++)
		arp_tmr();
	net_unlock();

	if (arp_tx_capture != NULL) {
		nbuf_free(arp_tx_capture);
		arp_tx_capture = NULL;
	}
	net_if_remove(&arp_fake_if);
	printk("  arp resolve flow OK\n");
}

/* ---- suite entry --------------------------------------------------------- */

static void test_net_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	EAS_TEST_RESET();

	printk("\n[test_net] running net stack unit tests...\n");

	test_nbuf_put_push_pull();
	test_nbuf_refcount();
	test_nbuf_chain_basic();
	test_nbuf_chain_refcount();
	test_nbuf_pullup();
	test_nbuf_append();
	test_nbuf_clone();
	test_tx_error_contract();
	test_nbuf_chksum_chain();
	test_byteorder();
	test_ipv4_parse();
	test_net_if_route();
	test_ipv4_input_negative();
	test_icmp_echo();
	test_udp_demux();
	test_udp_demux_specificity();
	test_dns_qname_bound();
	test_arp_resolve();
	test_arp_policy();
	test_arp_no_evict_when_full();

	if (EAS_TEST_FAILURES() == 0)
		printk("\n[test_net] ALL PASSED\n");
	else
		printk("\n[test_net] %d FAILURE(S)\n", EAS_TEST_FAILURES());
}

EAS_SHELL_CMD_ADD(test_net, test_net_cmd, "run net stack unit tests");
