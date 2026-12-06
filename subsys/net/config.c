/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Startup IPv4 configuration from Kconfig
 *
 * The deployment-configuration layer (Zephyr's net_config in
 * miniature): NIC drivers claim their interfaces unaddressed; this
 * applies the NET_MY_IPV4_* strings to the first registered
 * interface, brings it up and makes it the default route -- after
 * the hardware exists (i.e. after the board ran dt_init_late()).
 */

#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/init.h>
#include <eas/log.h>
#include <eas/net/net.h>
#include <eas/net/net_config.h>
#include <eas/net/net_if.h>

#ifdef CONFIG_DHCP
#include <eas/net/dhcp.h>
#endif

#include <generated/dt_devices.h>

EAS_LOG_MODULE_DECLARE(net);

#ifdef CONFIG_NET_CONFIG_SETTINGS
/** "a.b.c.d" -> u32, host order (NET_MAKE_IP layout).  Returns 0 on
 *  success, -1 on malformed input.  (Only the static-strings
 *  fallback parses; a DHCP-only build has nothing to parse.) */
static int parse_ipv4(const char *s, uint32_t *out)
{
	uint32_t ip = 0;

	for (unsigned int field = 0; field < 4; field++) {
		unsigned int v = 0;
		unsigned int digits = 0;

		while (*s >= '0' && *s <= '9') {
			v = v * 10u + (unsigned int)(*s - '0');
			if (++digits > 3 || v > 255)
				return -1;
			s++;
		}
		if (digits == 0)
			return -1;
		ip = (ip << 8) | v;
		if (field < 3) {
			if (*s != '.')
				return -1;
			s++;
		}
	}
	if (*s != '\0')
		return -1;

	/* The stack stores IPv4 addresses in network byte order
	 * (NET_MAKE_IP packs through net_htonl); so does the parser. */
	*out = net_htonl(ip);
	return 0;
}
#endif /* CONFIG_NET_CONFIG_SETTINGS */

int net_config_init(void)
{
	struct net_if *iface = net_if_first();

	if (iface == NULL)
		return -1;

#ifdef CONFIG_DHCP
	/* Dynamic first: an unaddressed-but-up interface is exactly
	 * what the exchange needs (dhcp.c explains why).  The static
	 * strings below survive as the no-server fallback. */
	struct eas_dhcp_lease lease;

	if (eas_dhcp_acquire(iface, &lease) == 0) {
		EAS_LOG_INF(net, "eth0 up via dhcp %u.%u.%u.%u gw %u.%u.%u.%u",
			    NET_IP4_OCTET0(lease.ip), NET_IP4_OCTET1(lease.ip),
			    NET_IP4_OCTET2(lease.ip), NET_IP4_OCTET3(lease.ip),
			    NET_IP4_OCTET0(lease.gw), NET_IP4_OCTET1(lease.gw),
			    NET_IP4_OCTET2(lease.gw), NET_IP4_OCTET3(lease.gw));
		return 0;
	}
	EAS_LOG_INF(net, "dhcp: no server, falling back to static");
#endif

#ifndef CONFIG_NET_CONFIG_SETTINGS
	/* No deployment strings compiled in: nothing to fall back to.
	 * The DHCP path above (when enabled) already had its shot. */
	return -1;
#else
	uint32_t addr;
	uint32_t mask;
	uint32_t gw;

	if (parse_ipv4(CONFIG_NET_MY_IPV4_ADDR, &addr) != 0 ||
	    parse_ipv4(CONFIG_NET_MY_IPV4_NETMASK, &mask) != 0 ||
	    parse_ipv4(CONFIG_NET_MY_IPV4_GATEWAY, &gw) != 0)
		return -1;

	net_if_set_ipaddr(iface, addr);
	net_if_set_netmask(iface, mask);
	net_if_set_gw(iface, gw);
	net_if_set_up(iface);
	net_if_set_default(iface);
	return 0;
#endif
}

#ifdef DT_ETH_DEVICE_COUNT
/* SYSTEM-level auto-start (prio 60): the closing step of the net
 * chain -- stack init (prio 30), board NIC facts (prio 40), late
 * DT phase (prio 50), then addresses on the first interface.
 * Registered only when the board's devicetree actually has a NIC,
 * so NET-without-NIC builds stay quiet. */
static int net_config_entry(void)
{
	int rc = net_config_init();

	if (rc == 0)
		EAS_LOG_INF(net, "eth0 up");
	return rc;
}
EAS_SYS_INIT(net_config_entry, SYSTEM, 60);
#endif
