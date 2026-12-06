/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "test_dhcp" shell command -- DISCOVER/OFFER/REQUEST/ACK
 *
 * Drives the real client (eas_dhcp_acquire) on a fake interface
 * against an emulated server: acquire runs on its own thread, the
 * test watches the wire for the DISCOVER, injects a matching OFFER,
 * watches the REQUEST, and injects the ACK -- then asserts the lease
 * landed on the interface.  A wrong-xid OFFER is fed first to prove
 * the client keeps waiting.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/net/checksum.h>
#include <eas/net/dhcp.h>
#include <eas/net/err.h>
#include <eas/net/ethernet.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/prot.h>
#include <eas/net/socket.h>

#include "test_assert.h"

EAS_TEST_DEFINE_COUNTER();

/* ---- fake interface: capture the client's broadcasts ------------ */

static struct device dhcp_fake_dev;
static struct net_if dhcp_fake_if;
static uint8_t wire[344]; /* IP + UDP + BOOTP(300) */
static size_t wire_len;
static uint32_t wire_count;

static net_err_t dhcp_capture(struct net_if *iface, struct nbuf *nb, uint32_t next)
{
	(void)iface;
	(void)next;
	size_t take = nb->len < sizeof(wire) ? nb->len : sizeof(wire);

	wire_len = nbuf_copyout(nb, 0, wire, take);
	wire_count++;
	return NET_ERR_OK; /* ipv4_output consumes the nbuf on OK */
}

/* ---- emulated server ------------------------------------------------ */

static uint8_t our_mac[ETH_ADDR_LEN] = {0x02, 0x00, 0x00, 0x00, 0x88, 0x0A};
static uint32_t srv_ip; /* host order */
static uint32_t offer_ip;

static void bootp_reply(uint8_t *msg, uint8_t type, uint32_t xid_host)
{
	memset(msg, 0, 300);
	msg[0] = 2; /* BOOTREPLY */
	msg[1] = 1;
	msg[2] = ETH_ADDR_LEN;
	msg[4] = (uint8_t)(xid_host >> 24);
	msg[5] = (uint8_t)(xid_host >> 16);
	msg[6] = (uint8_t)(xid_host >> 8);
	msg[7] = (uint8_t)xid_host;
	msg[16] = (uint8_t)(offer_ip >> 24);
	msg[17] = (uint8_t)(offer_ip >> 16);
	msg[18] = (uint8_t)(offer_ip >> 8);
	msg[19] = (uint8_t)offer_ip;
	memcpy(msg + 28, our_mac, ETH_ADDR_LEN);
	msg[236] = 0x63;
	msg[237] = 0x82;
	msg[238] = 0x53;
	msg[239] = 0x63;

	uint8_t *p = msg + 240;
	uint8_t mask[4] = {255, 255, 255, 0};
	uint8_t gw[4];
	uint8_t dns[4];
	uint8_t lease4[4] = {0, 0, 0x0E, 0x10}; /* 3600 s */

	gw[0] = dns[0] = (uint8_t)(srv_ip >> 24);
	gw[1] = dns[1] = (uint8_t)(srv_ip >> 16);
	gw[2] = dns[2] = (uint8_t)(srv_ip >> 8);
	gw[3] = dns[3] = (uint8_t)srv_ip;
	p[0] = 53;
	p[1] = 1;
	p[2] = type;
	p += 3;
	p[0] = 1;
	p[1] = 4;
	memcpy(p + 2, mask, 4);
	p += 6;
	p[0] = 3;
	p[1] = 4;
	memcpy(p + 2, gw, 4);
	p += 6;
	p[0] = 6;
	p[1] = 4;
	memcpy(p + 2, dns, 4);
	p += 6;
	p[0] = 51;
	p[1] = 4;
	memcpy(p + 2, lease4, 4);
	p += 6;
	p[0] = 54;
	p[1] = 4;
	memcpy(p + 2, gw, 4);
	p += 6;
	p[0] = 255; /* END */
}

static void dhcp_inject(uint8_t type, uint32_t xid_host)
{
	uint16_t frame_len = (uint16_t)(ETH_HDR_LEN + IPv4_HDR_LEN + UDP_HDR_LEN + 300);
	/* Forward construction (put, not push): alloc(0, N) has no
	 * headroom, so headers are laid down in wire order and the
	 * checksum runs on a pulled view -- the tcp_inject shape. */
	struct nbuf *nb = nbuf_alloc(0, frame_len);
	uint8_t bootp[300];

	TEST_ASSERT_NOT_NULL(nb, "inject nbuf_alloc failed");
	bootp_reply(bootp, type, xid_host);

	struct eth_hdr *eth = nbuf_put(nb, ETH_HDR_LEN);

	memset(eth->dst, 0xFF, ETH_ADDR_LEN);
	memcpy(eth->src, our_mac, ETH_ADDR_LEN); /* fake server MAC */
	eth->type = net_htons(ETH_TYPE_IPv4);

	struct ipv4_hdr *ip = nbuf_put(nb, IPv4_HDR_LEN);
	uint32_t src = net_htonl(srv_ip);
	uint32_t dst = 0xFFFFFFFFu;

	memset(ip, 0, IPv4_HDR_LEN);
	ip->ver_ihl = (4u << 4) | 5u;
	ip->tot_len = net_htons((uint16_t)(IPv4_HDR_LEN + UDP_HDR_LEN + 300));
	ip->ttl = 64;
	ip->proto = IPv4_PROTO_UDP;
	ip->src = src;
	ip->dst = dst;

	struct udp_hdr *udp = nbuf_put(nb, UDP_HDR_LEN);

	udp->src_port = net_htons(67);
	udp->dst_port = net_htons(68);
	udp->len = net_htons((uint16_t)(UDP_HDR_LEN + 300));
	udp->chksum = 0;

	memcpy(nbuf_put(nb, 300), bootp, 300);

	/* Checksum with the UDP header at the head of the view. */
	nbuf_pull(nb, ETH_HDR_LEN + IPv4_HDR_LEN);
	udp->chksum = net_chksum_udp(nb, src, dst, (uint16_t)(UDP_HDR_LEN + 300));
	nbuf_push(nb, ETH_HDR_LEN + IPv4_HDR_LEN);

	ip->chksum = 0;
	ip->chksum = net_chksum_ip(ip, IPv4_HDR_LEN);

	net_lock();
	net_ethernet_in(nb, &dhcp_fake_if);
	net_unlock();
}

/* ---- the client under test ----------------------------------------- */

static struct eas_thread acq_tcb;
static char acq_stack[2048]; /* frames are static; shallow call depth */
static volatile int acq_rc = -2;
static volatile int acq_done;
static struct eas_dhcp_lease acq_lease;

static void acq_thread(void *arg)
{
	(void)arg;
	acq_rc = eas_dhcp_acquire(&dhcp_fake_if, &acq_lease);
	acq_done = 1;
}

/* Wait until @p cond turns true (polling, bounded). */
static int wait_for(volatile uint32_t *val, uint32_t want, int ms)
{
	for (int t = 0; t < ms; t += 20) {
		if (*val >= want)
			return 1;
		eas_thread_sleep(20);
	}
	return *val >= want;
}

/* Offset of the BOOTP message inside a captured frame (IP+UDP). */
#define WIRE_BOOTP (IPv4_HDR_LEN + UDP_HDR_LEN)

static uint32_t wire_xid(void)
{
	const uint8_t *p = wire + WIRE_BOOTP + 4;

	return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static uint8_t wire_msg_type(void)
{
	const uint8_t *opts = wire + WIRE_BOOTP + 240;
	const uint8_t *end = wire + wire_len;

	for (size_t i = 0; i + 1 < (size_t)(end - opts);) {
		if (opts[i] == 53u && opts[i + 1] == 1u)
			return opts[i + 2];
		if (opts[i] == 255u)
			return 0;
		i += 2u + opts[i + 1];
	}
	return 0;
}

static void test_dhcp_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	EAS_TEST_RESET();

	memset(&dhcp_fake_dev, 0, sizeof(dhcp_fake_dev));
	struct net_if *saved_default = net_if_default;

	net_if_add(&dhcp_fake_if, &dhcp_fake_dev, NULL, NULL, 0, 0, 0);
	net_if_set_up(&dhcp_fake_if);
	dhcp_fake_if.output = dhcp_capture;
	memcpy(dhcp_fake_if.hwaddr, our_mac, ETH_ADDR_LEN);
	dhcp_fake_if.hwaddr_len = NET_IF_MAC_LEN;
	dhcp_fake_if.mtu = 1500;

	/* Minimal UDP-inject probe: does a fake-iface datagram reach a
	 * bound socket at all? */
	{
		int ps = socket(AF_INET, SOCK_DGRAM, 0);
		struct sockaddr_in pl;

		memset(&pl, 0, sizeof(pl));
		pl.sin_family = AF_INET;
		pl.sin_port = net_htons(9999);
		TEST_ASSERT_EQ(bind(ps, (const struct sockaddr *)&pl, sizeof(pl)), 0L,
			       "probe bind failed");
		struct sockaddr_in pd;

		memset(&pd, 0, sizeof(pd));
		pd.sin_family = AF_INET;
		pd.sin_port = net_htons(53);
		pd.sin_addr.s_addr = 0xFFFFFFFFu;
		sendto(ps, "?", 1, (const struct sockaddr *)&pd, sizeof(pd));

		/* Reply to :9999, built forward (no headroom in alloc(0,N)). */
		uint16_t pflen = (uint16_t)(ETH_HDR_LEN + IPv4_HDR_LEN + UDP_HDR_LEN + 4);
		struct nbuf *nb = nbuf_alloc(0, pflen);
		struct eth_hdr *eth = nbuf_put(nb, ETH_HDR_LEN);

		memset(eth->dst, 0xFF, ETH_ADDR_LEN);
		memcpy(eth->src, our_mac, ETH_ADDR_LEN);
		eth->type = net_htons(ETH_TYPE_IPv4);
		struct ipv4_hdr *ip = nbuf_put(nb, IPv4_HDR_LEN);
		uint32_t src = net_htonl(0xC0A85835u); /* 192.168.88.53 */

		memset(ip, 0, IPv4_HDR_LEN);
		ip->ver_ihl = (4u << 4) | 5u;
		ip->tot_len = net_htons((uint16_t)(IPv4_HDR_LEN + UDP_HDR_LEN + 4));
		ip->ttl = 64;
		ip->proto = IPv4_PROTO_UDP;
		ip->src = src;
		ip->dst = 0xFFFFFFFFu;
		struct udp_hdr *udp = nbuf_put(nb, UDP_HDR_LEN);

		udp->src_port = net_htons(53);
		udp->dst_port = net_htons(9999);
		udp->len = net_htons((uint16_t)(UDP_HDR_LEN + 4));
		udp->chksum = 0;
		memset(nbuf_put(nb, 4), 0xA5, 4);
		nbuf_pull(nb, ETH_HDR_LEN + IPv4_HDR_LEN);
		udp->chksum = net_chksum_udp(nb, src, 0xFFFFFFFFu, (uint16_t)(UDP_HDR_LEN + 4));
		nbuf_push(nb, ETH_HDR_LEN + IPv4_HDR_LEN);
		ip->chksum = 0;
		ip->chksum = net_chksum_ip(ip, IPv4_HDR_LEN);
		net_lock();
		net_ethernet_in(nb, &dhcp_fake_if);
		net_unlock();
		struct timeval tv = {.tv_sec = 0, .tv_usec = 500000};
		uint8_t pb[4];
		struct sockaddr_in pf;
		socklen_t pfl2 = sizeof(pf);
		int pn;

		setsockopt(ps, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		pn = recvfrom(ps, pb, sizeof(pb), (struct sockaddr *)&pf, &pfl2);
		TEST_ASSERT_EQ(pn, 4L, "fake-iface UDP inject did not reach the socket");
		closesocket(ps);
	}

	srv_ip = 0xC0A85801u;   /* 192.168.88.1 */
	offer_ip = 0xC0A85832u; /* 192.168.88.50 */
	wire_count = 0;
	wire_len = 0;
	acq_rc = -2;
	acq_done = 0;
	memset(&acq_lease, 0, sizeof(acq_lease));

	eas_thread_create(&acq_tcb, "dhcp_acq", 10, acq_stack, sizeof(acq_stack), acq_thread, NULL);

	/* DISCOVER on the wire, addressed to 255.255.255.255:67. */
	TEST_ASSERT_TRUE(wait_for(&wire_count, 1, 3000), "no DISCOVER captured");
	struct udp_hdr *udp = (struct udp_hdr *)(wire + IPv4_HDR_LEN);

	TEST_ASSERT_EQ(net_ntohs(udp->dst_port), 67L, "DISCOVER not to server port");
	TEST_ASSERT_EQ(net_ntohs(udp->src_port), 68L, "DISCOVER not from client port");
	TEST_ASSERT_EQ(wire_msg_type(), 1L, "first message is not a DISCOVER");
	uint32_t xid = wire_xid();

	/* A wrong-xid OFFER must be ignored: the client keeps waiting. */
	dhcp_inject(2 /* OFFER */, xid ^ 0xFFFFFFFFu);
	eas_thread_sleep(100);
	TEST_ASSERT_EQ(wire_count, 1u, "client reacted to a foreign xid");

	/* The real OFFER, then the REQUEST echoing it. */
	dhcp_inject(2, xid);
	TEST_ASSERT_TRUE(wait_for(&wire_count, 2, 3000), "no REQUEST after OFFER");
	TEST_ASSERT_EQ(wire_msg_type(), 3L, "second message is not a REQUEST");

	/* ACK: the lease lands on the interface. */
	dhcp_inject(5, xid);
	TEST_ASSERT_TRUE(wait_for((volatile uint32_t *)&acq_done, 1, 5000) || acq_done == 1,
			 "acquire did not finish");

	TEST_ASSERT_EQ(acq_rc, 0L, "acquire failed");
	TEST_ASSERT_EQ(net_if_ip_addr(&dhcp_fake_if), (long)net_htonl(offer_ip),
		       "leased address not applied");
	TEST_ASSERT_EQ(acq_lease.lease_secs, 3600u, "lease time not learned");
	TEST_ASSERT_EQ(acq_lease.dns, (long)net_htonl(srv_ip), "DNS option not learned");

	/* Restore the world: the real eth0 (if any) stays the default. */
	net_if_remove(&dhcp_fake_if);
	net_if_set_default(saved_default);

	if (EAS_TEST_FAILURES() == 0)
		printk("\n[test_dhcp] ALL PASSED\n");
	else
		printk("\n[test_dhcp] %u FAILURE(S)\n", (unsigned)EAS_TEST_FAILURES());
}

EAS_SHELL_CMD_ADD(test_dhcp, test_dhcp_cmd, "exercise the DHCP client against an emulated server");
