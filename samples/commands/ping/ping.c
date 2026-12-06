/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ICMP echo (ping) sample
 *
 * Sends four echo requests and waits for each reply, printing the
 * round-trip time.  The destination defaults to the QEMU user-network
 * gateway (10.0.2.2); pass a dotted address to target another host:
 *
 *   $ ping                       (QEMU: gateway 10.0.2.2)
 *   $ ping 192.168.10.1          (hardware: the Pi)
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/clock.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/net/icmp.h>
#include <eas/net/ipv4.h>
#include <eas/net/net.h>
#ifdef CONFIG_DNS
#include <eas/net/dns.h>
#endif
#include <eas/net/net_if.h>

#define PING_COUNT   4u
#define PING_TIMEOUT 1000u   /* ms per request */
#define PING_ID      0x4252u /* "BR" */

/* Human-readable net_err_t names for the send-failure path: a raw
 * negative enum tells the user nothing. */
static const char *ping_err_name(net_err_t err)
{
	switch (err) {
		case NET_ERR_RTE:
			return "no route (off-subnet with no gateway?)";
		case NET_ERR_MEM:
			return "out of memory";
		case NET_ERR_BUF:
			return "no buffer space";
		case NET_ERR_VAL:
			return "bad address";
		case NET_ERR_ARG:
			return "bad argument";
		case NET_ERR_IF:
			return "interface error";
		default:
			return "send error";
	}
}

static void ping_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	uint32_t dest_ip = NET_MAKE_IP(10, 0, 2, 2);

	if (argc > 2) {
		printk("usage: ping [a.b.c.d | hostname]\n");
		return;
	}
	if (argc == 2) {
		if (ipv4_parse(argv[1], &dest_ip)) {
			/* dotted quad: nothing to do */
		}
#ifdef CONFIG_DNS
		else if (eas_dns_resolve(argv[1], &dest_ip) == 0) {
			printk("[ping] %s -> %u.%u.%u.%u\n", argv[1], NET_IP4_OCTET0(dest_ip),
			       NET_IP4_OCTET1(dest_ip), NET_IP4_OCTET2(dest_ip),
			       NET_IP4_OCTET3(dest_ip));
		}
#endif
		else {
			printk("usage: ping [a.b.c.d"
#ifdef CONFIG_DNS
			       " | hostname"
#endif
			       "]\n");
			return;
		}
	}

	if (net_if_default == NULL) {
		printk("ping: no network device\n");
		return;
	}

	printk("\n[ping] %u.%u.%u.%u, %u packets\n", NET_IP4_OCTET0(dest_ip),
	       NET_IP4_OCTET1(dest_ip), NET_IP4_OCTET2(dest_ip), NET_IP4_OCTET3(dest_ip),
	       PING_COUNT);

	uint32_t got = 0, total_ms = 0;

	for (uint16_t seq = 1; seq <= PING_COUNT; seq++) {
		eas_tick_t t0 = eas_tick_get();

		net_err_t err = icmp_echo_request(dest_ip, PING_ID, seq);
		if (err != NET_ERR_OK) {
			printk("  seq=%u: send failed: %s (%d)\n", seq, ping_err_name(err), err);
			continue;
		}

		uint32_t src_ip = 0;
		bool replied = false;

		for (uint32_t waited = 0; waited <= PING_TIMEOUT; waited += 20) {
			eas_thread_sleep(20);
			if (icmp_echo_reply_take(PING_ID, seq, &src_ip)) {
				replied = true;
				break;
			}
		}

		if (replied) {
			uint32_t rtt = EAS_TICKS_TO_MS(eas_tick_get() - t0);

			got++;
			total_ms += rtt;
			printk("  seq=%u: reply from %u.%u.%u.%u time=%ums\n", seq,
			       NET_IP4_OCTET0(src_ip), NET_IP4_OCTET1(src_ip),
			       NET_IP4_OCTET2(src_ip), NET_IP4_OCTET3(src_ip), rtt);
		} else {
			printk("  seq=%u: timeout\n", seq);
		}
	}

	if (got > 0)
		printk("\n[ping] %u/%u replies, avg %ums\n", got, PING_COUNT, total_ms / got);
	else
		printk("\n[ping] 0/%u replies\n", PING_COUNT);
}

EAS_SHELL_CMD_ADD(ping, ping_cmd, "ping a host [a.b.c.d | hostname]");
