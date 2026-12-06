/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "test_udp" shell command -- on-wire UDP echo round-trip
 *
 * Sends a datagram to a UDP echo server on port 7777 and checks the
 * echo reply.  The destination defaults to the QEMU user-network
 * gateway (10.0.2.2); pass a dotted address to target another host:
 *
 *   python3 scripts/test_net_helper.py &
 *   cmake --build build/qemu_riscv64 --target qemu
 *   $ test_udp                     (QEMU: echo via 10.0.2.2)
 *   $ test_udp 192.168.10.1        (hardware: echo via the Pi)
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/net/err.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/udp.h>

#include "test_assert.h"

EAS_TEST_DEFINE_COUNTER();

#define ECHO_PORT    7777u
#define ECHO_WAIT_MS 4000u

static struct nbuf *g_echo_nb;
static uint32_t g_echo_src_ip;
static uint16_t g_echo_src_port;
static volatile bool g_echo_got;

static void echo_recv(void *arg, struct udp_sock *sock, struct nbuf *nb, uint32_t src_ip,
		      uint16_t src_port)
{
	(void)arg;
	(void)sock;
	g_echo_nb = nb;
	g_echo_src_ip = src_ip;
	g_echo_src_port = src_port;
	g_echo_got = true;
}

static void test_udp_echo(uint32_t dest_ip)
{
	struct net_if *iface = net_if_default;
	if (iface == NULL) {
		printk("  udp echo: SKIPPED (no network device)\n");
		return;
	}

	static const uint8_t payload[] = "eastra udp echo test";

	/* Reset the exchange state: g_echo_got stays set from a previous
	 * run, which would end the wait loop before this run's reply
	 * arrives -- and the assert would then read a stale/NULL
	 * g_echo_nb (through NULL, the vector table at 0x0 is readable
	 * on Cortex-M, so it fails with a bogus payload mismatch
	 * instead of faulting). */
	g_echo_got = false;
	g_echo_nb = NULL;

	struct udp_sock *sock = udp_new();
	TEST_ASSERT_NOT_NULL(sock, "udp_new failed");
	TEST_ASSERT_EQ(udp_bind(sock, 0, ECHO_PORT), NET_ERR_OK, "udp_bind failed");
	udp_recv(sock, echo_recv, NULL);

	struct nbuf *tx = nbuf_alloc(NET_NBUF_HEADROOM, sizeof(payload) - 1);
	TEST_ASSERT_NOT_NULL(tx, "tx nbuf_alloc failed");
	memcpy(nbuf_put(tx, sizeof(payload) - 1), payload, sizeof(payload) - 1);

	net_err_t err = udp_sendto(sock, tx, dest_ip, ECHO_PORT);
	if (err != NET_ERR_OK) {
		/* udp_sendto returns the buffer on failure. */
		nbuf_free(tx);
	}
	TEST_ASSERT_EQ(err, NET_ERR_OK, "udp_sendto failed");

	for (uint32_t waited = 0; waited < ECHO_WAIT_MS && !g_echo_got; waited += 50)
		eas_thread_sleep(50);

	if (!g_echo_got) {
		TEST_CHECK(false, "no echo reply within timeout (host echo server running?)");
		udp_remove(sock);
		return;
	}

	TEST_ASSERT_TRUE(g_echo_nb->len == sizeof(payload) - 1 &&
				 memcmp(g_echo_nb->payload, payload, g_echo_nb->len) == 0,
			 "echo payload mismatch");
	nbuf_free(g_echo_nb);
	g_echo_nb = NULL;
	printk("  udp echo round-trip OK (host %u.%u.%u.%u:%u)\n", NET_IP4_OCTET0(dest_ip),
	       NET_IP4_OCTET1(dest_ip), NET_IP4_OCTET2(dest_ip), NET_IP4_OCTET3(dest_ip),
	       ECHO_PORT);

	udp_remove(sock);
}

static void test_udp_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	uint32_t dest_ip = NET_MAKE_IP(10, 0, 2, 2);

	if (argc > 2 || (argc == 2 && !ipv4_parse(argv[1], &dest_ip))) {
		printk("usage: test_udp [a.b.c.d]\n");
		return;
	}

	EAS_TEST_RESET();

	printk("\n[test_udp] running on-wire UDP echo test...\n");

	test_udp_echo(dest_ip);

	if (EAS_TEST_FAILURES() == 0)
		printk("\n[test_udp] ALL PASSED\n");
	else
		printk("\n[test_udp] %d FAILURE(S)\n", EAS_TEST_FAILURES());
}

EAS_SHELL_CMD_ADD(test_udp, test_udp_cmd, "run UDP echo test [a.b.c.d]");
