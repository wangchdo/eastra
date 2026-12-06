/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "netstress" shell command -- on-wire UDP stress tests
 *
 * Three roles, paired with scripts/netstress_helper.py on the Pi:
 *
 *   tx    flood datagrams at the Pi sink   (TX throughput)
 *   rx    receive a flood from the Pi      (RX throughput)
 *   echo  sequence-numbered round-trips    (loss + RTT)
 *
 * Examples (Pi 192.168.10.1, board 192.168.10.10, direct cable):
 *
 *   Pi> python scripts/netstress_helper.py sink --time 25
 *   $  netstress tx 1000 1200 0 192.168.10.1
 *
 *   Pi> python scripts/netstress_helper.py flood --time 8
 *   $  netstress rx 5000
 *
 *   Pi> python scripts/netstress_helper.py echoer --time 25
 *   $  netstress echo 100 192.168.10.1
 */

#include <limits.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/net/err.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/nbuf.h>
#include <eas/net/udp.h>

/* UDP ports the two ends agree on. */
#define SINK_PORT  9998u /* PC helper "sink" listens here (tx test)  */
#define FLOOD_PORT 9999u /* board listens here (rx test)             */
#define ECHO_PORT  7777u /* PC helper "echoer" (same as test_udp)    */

#define MAX_DGRAM       1472u /* 1500 - IPv4(20) - UDP(8)              */
#define RX_FILL_BYTE    0xA5u /* flood payload pattern                 */
#define ECHO_TIMEOUT_MS 100u  /* per-datagram; direct link RTT < 1 ms  */

#define DEFAULT_COUNT 1000u
#define DEFAULT_SIZE  1200u
#define DEFAULT_RX_MS 5000u
#define DEFAULT_ECHO  100u

/* The kernel libc has no stdlib: parse decimal by hand. */
static bool parse_u32(const char *s, uint32_t *v)
{
	if (s == NULL || *s == '\0')
		return false;

	uint64_t acc = 0;

	for (; *s; s++) {
		if (*s < '0' || *s > '9')
			return false;
		acc = acc * 10u + (uint64_t)(*s - '0');
		if (acc > UINT32_MAX)
			return false;
	}
	*v = (uint32_t)acc;
	return true;
}

/* ---- rx: flood receiver ------------------------------------------------ */

static volatile uint32_t g_rx_pkts;
static volatile uint32_t g_rx_bytes;
static volatile uint32_t g_rx_bad;

static void rx_recv(void *arg, struct udp_sock *sock, struct nbuf *nb, uint32_t src_ip,
		    uint16_t src_port)
{
	(void)arg;
	(void)sock;
	(void)src_ip;
	(void)src_port;

	g_rx_pkts++;
	g_rx_bytes += nb->len;

	/* Integrity spot-check: every flooded datagram ends in 0xA5.
	 * A mismatch means something below UDP mangled the frame. */
	if (nb->len < 1 || nb->payload[nb->len - 1] != RX_FILL_BYTE)
		g_rx_bad++;

	nbuf_free(nb);
}

static void netstress_rx(uint32_t window_ms)
{
	if (net_if_default == NULL) {
		printk("  rx: SKIPPED (no network device)\n");
		return;
	}

	g_rx_pkts = 0;
	g_rx_bytes = 0;
	g_rx_bad = 0;

	struct udp_sock *sock = udp_new();
	if (sock == NULL) {
		printk("  rx: udp_new failed\n");
		return;
	}
	if (udp_bind(sock, 0, FLOOD_PORT) != NET_ERR_OK) {
		printk("  rx: udp_bind failed (port busy?)\n");
		udp_remove(sock);
		return;
	}
	udp_recv(sock, rx_recv, NULL);

	printk("  rx: listening on :%u for %u ms (PC: netstress_helper.py flood)...\n", FLOOD_PORT,
	       window_ms);

	uint32_t t0 = eas_tick_get();
	eas_thread_sleep(EAS_MS_TO_TICKS(window_ms));
	uint32_t dt = eas_tick_get() - t0;

	udp_remove(sock);

	/* bytes/ms == kbit/s */
	uint32_t kbps = dt > 0 ? (uint32_t)((uint64_t)g_rx_bytes * 8u / dt) : 0;
	uint32_t pps = dt > 0 ? g_rx_pkts * 1000u / dt : 0;
	printk("  rx: %u datagrams, %u bytes in %u ms -> %u kbit/s, %u pps\n", g_rx_pkts,
	       g_rx_bytes, dt, kbps, pps);
	if (g_rx_bad != 0)
		printk("  rx: %u CORRUPT datagrams (payload pattern mismatch)\n", g_rx_bad);
	printk("  rx: loss = (PC \"sent\" - %u) / PC sent\n", g_rx_pkts);
}

/* ---- tx: flood sender -------------------------------------------------- */

static void netstress_tx(uint32_t dest_ip, uint32_t count, uint32_t size, uint32_t gap_ms)
{
	if (net_if_default == NULL) {
		printk("  tx: SKIPPED (no network device)\n");
		return;
	}

	struct udp_sock *sock = udp_new();
	if (sock == NULL) {
		printk("  tx: udp_new failed\n");
		return;
	}
	if (udp_bind(sock, 0, 0) != NET_ERR_OK) { /* ephemeral port */
		printk("  tx: udp_bind failed\n");
		udp_remove(sock);
		return;
	}

	printk("  tx: %u datagrams of %u B -> %u.%u.%u.%u:%u (gap %u ms)...\n", count, size,
	       NET_IP4_OCTET0(dest_ip), NET_IP4_OCTET1(dest_ip), NET_IP4_OCTET2(dest_ip),
	       NET_IP4_OCTET3(dest_ip), SINK_PORT, gap_ms);

	uint32_t sent = 0, failed = 0, oom = 0;
	uint32_t t0 = eas_tick_get();

	for (uint32_t i = 0; i < count; i++) {
		struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, (uint16_t)size);
		if (nb == NULL) {
			oom++;
			if (gap_ms != 0)
				eas_thread_sleep(EAS_MS_TO_TICKS(gap_ms));
			continue;
		}

		uint8_t *p = nbuf_put(nb, (uint16_t)size);
		if (p == NULL) {
			nbuf_free(nb);
			failed++;
			continue;
		}
		memset(p, (int)RX_FILL_BYTE, size);
		p[0] = (uint8_t)i;
		p[1] = (uint8_t)(i >> 8);
		p[2] = (uint8_t)(i >> 16);
		p[3] = (uint8_t)(i >> 24);

		net_err_t err = udp_sendto(sock, nb, dest_ip, SINK_PORT);
		if (err != NET_ERR_OK) {
			/* udp_sendto returns the buffer on failure. */
			nbuf_free(nb);
			failed++;
		} else {
			sent++;
		}

		if (gap_ms != 0)
			eas_thread_sleep(EAS_MS_TO_TICKS(gap_ms));
	}

	uint32_t dt = eas_tick_get() - t0;
	uint32_t kbps = dt > 0 ? (uint32_t)((uint64_t)sent * size * 8u / dt) : 0;
	uint32_t pps = dt > 0 ? sent * 1000u / dt : 0;

	udp_remove(sock);

	printk("  tx: %u/%u sent, %u failed, %u oom in %u ms -> %u kbit/s, %u pps\n", sent, count,
	       failed, oom, dt, kbps, pps);
	printk("  tx: PC sink should report %u datagrams\n", sent);
}

/* ---- echo: loss + RTT -------------------------------------------------- */

/* One in-flight datagram at a time: the recv callback stashes the
 * reply of the current sequence number; the sender thread matches it. */
static volatile bool g_echo_got;
static volatile uint32_t g_echo_t0; /* tick at send time of the in-flight seq */
static volatile uint32_t g_echo_rtt;

static void echo_recv(void *arg, struct udp_sock *sock, struct nbuf *nb, uint32_t src_ip,
		      uint16_t src_port)
{
	(void)arg;
	(void)sock;
	(void)src_ip;
	(void)src_port;

	/* Reply payload echoes the 4-byte sequence we sent; on a direct
	 * link there is at most one in flight, so any reply is the one
	 * we are waiting for. */
	if (nb->len == 4)
		g_echo_rtt = eas_tick_get() - g_echo_t0;
	g_echo_got = true;

	nbuf_free(nb);
}

static void netstress_echo(uint32_t dest_ip, uint32_t count)
{
	if (net_if_default == NULL) {
		printk("  echo: SKIPPED (no network device)\n");
		return;
	}

	struct udp_sock *sock = udp_new();
	if (sock == NULL) {
		printk("  echo: udp_new failed\n");
		return;
	}
	if (udp_bind(sock, 0, 0) != NET_ERR_OK) {
		printk("  echo: udp_bind failed\n");
		udp_remove(sock);
		return;
	}
	/* Connected: only the echoer's datagrams are delivered. */
	udp_connect(sock, dest_ip, ECHO_PORT);
	udp_recv(sock, echo_recv, NULL);

	printk("  echo: %u round-trips -> %u.%u.%u.%u:%u...\n", count, NET_IP4_OCTET0(dest_ip),
	       NET_IP4_OCTET1(dest_ip), NET_IP4_OCTET2(dest_ip), NET_IP4_OCTET3(dest_ip),
	       ECHO_PORT);

	uint32_t loss = 0;
	uint32_t min = UINT32_MAX, max = 0, sum = 0;

	for (uint32_t i = 0; i < count; i++) {
		struct nbuf *nb = nbuf_alloc(NET_NBUF_HEADROOM, 4);
		if (nb == NULL) {
			loss++; /* nothing went out */
			continue;
		}
		uint8_t *p = nbuf_put(nb, 4);
		p[0] = (uint8_t)i;
		p[1] = (uint8_t)(i >> 8);
		p[2] = (uint8_t)(i >> 16);
		p[3] = (uint8_t)(i >> 24);

		g_echo_got = false;
		g_echo_t0 = eas_tick_get();

		net_err_t err = udp_sendto(sock, nb, dest_ip, ECHO_PORT);
		if (err != NET_ERR_OK) {
			/* udp_sendto returns the buffer on failure. */
			nbuf_free(nb);
			loss++;
			continue;
		}

		uint32_t waited = 0;
		while (!g_echo_got && waited < ECHO_TIMEOUT_MS) {
			eas_thread_sleep(1);
			waited += EAS_MS_PER_TICK;
		}
		if (!g_echo_got) {
			loss++;
			continue;
		}

		uint32_t rtt = g_echo_rtt;
		if (rtt < min)
			min = rtt;
		if (rtt > max)
			max = rtt;
		sum += rtt;
	}

	udp_remove(sock);

	uint32_t ok = count - loss;
	uint32_t avg = ok > 0 ? sum / ok : 0;

	printk("  echo: %u/%u echoed, %u lost (%u%% loss)\n", ok, count, loss,
	       count > 0 ? loss * 100u / count : 0);
	printk("  echo: rtt min/avg/max = %u/%u/%u ms (tick granularity %u ms)\n",
	       min == UINT32_MAX ? 0 : min, avg, max, EAS_MS_PER_TICK);
}

/* ---- command ----------------------------------------------------------- */

static void netstress_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc < 2) {
		printk("usage: netstress tx [count=%u] [size=%u] [gap_ms=0] [a.b.c.d]\n",
		       DEFAULT_COUNT, DEFAULT_SIZE);
		printk("       netstress rx [ms=%u]\n", DEFAULT_RX_MS);
		printk("       netstress echo [count=%u] [a.b.c.d]\n", DEFAULT_ECHO);
		printk("       (PC side: python scripts/netstress_helper.py "
		       "<sink|flood|echoer>)\n");
		return;
	}

	if (strcmp(argv[1], "rx") == 0) {
		uint32_t ms = DEFAULT_RX_MS;
		if (argc > 3 || (argc == 3 && !parse_u32(argv[2], &ms))) {
			printk("usage: netstress rx [ms]\n");
			return;
		}
		netstress_rx(ms);
		return;
	}

	if (strcmp(argv[1], "tx") == 0) {
		uint32_t dest_ip = NET_MAKE_IP(10, 0, 2, 2); /* QEMU host alias */
		uint32_t count = DEFAULT_COUNT, size = DEFAULT_SIZE, gap = 0;

		/* Slots 2..4 are numbers while they parse as numbers;
		 * the first non-number is the dotted IP. */
		uint32_t vals[3] = {count, size, gap};
		uint32_t ai = 2;

		while (ai < argc && ai < 5 && parse_u32(argv[ai], &vals[ai - 2]))
			ai++;
		count = vals[0];
		size = vals[1];
		gap = vals[2];
		if (ai < argc && !ipv4_parse(argv[ai], &dest_ip)) {
			printk("usage: netstress tx [count] [size] [gap_ms] [a.b.c.d]\n");
			return;
		}
		if (ai < argc - 1) {
			printk("usage: netstress tx [count] [size] [gap_ms] [a.b.c.d]\n");
			return;
		}
		if (count == 0 || count > 100000u || size == 0 || size > MAX_DGRAM) {
			printk("  tx: count 1..100000, size 1..%u\n", MAX_DGRAM);
			return;
		}
		netstress_tx(dest_ip, count, size, gap);
		return;
	}

	if (strcmp(argv[1], "echo") == 0) {
		uint32_t dest_ip = NET_MAKE_IP(10, 0, 2, 2); /* QEMU host alias */
		uint32_t count = DEFAULT_ECHO;
		uint32_t ai = 2;

		if (ai < argc && parse_u32(argv[ai], &count))
			ai++;
		if (ai < argc && !ipv4_parse(argv[ai], &dest_ip)) {
			printk("usage: netstress echo [count] [a.b.c.d]\n");
			return;
		}
		if (count == 0 || count > 10000u) {
			printk("  echo: count 1..10000\n");
			return;
		}
		netstress_echo(dest_ip, count);
		return;
	}

	printk("usage: netstress tx [count] [size] [gap_ms] [a.b.c.d]\n");
	printk("       netstress rx [ms]\n");
	printk("       netstress echo [count] [a.b.c.d]\n");
}

EAS_SHELL_CMD_ADD(netstress, netstress_cmd, "UDP stress: tx|rx|echo [args]");
