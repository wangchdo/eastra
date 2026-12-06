/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Startup IPv4 configuration (Kconfig-driven)
 *
 * NIC drivers claim their interfaces unaddressed (net_eth_register);
 * the board calls net_config_init() once the hardware exists (after
 * dt_init_late()) to apply the NET_MY_IPV4_* Kconfig strings, bring
 * the first interface up and make it the default route.  Addresses
 * are deployment facts: they live in Kconfig (defconfig or an APPS
 * .config fragment), change there per network -- never in
 * devicetree or board code.
 */

#ifndef EAS_NET_NET_CONFIG_H
#define EAS_NET_NET_CONFIG_H

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Apply the Kconfig IPv4 configuration.
 *
 * Must run after the interface exists (driver init) and after
 * net_init(); typically right after dt_init_late() in the board's
 * main thread.
 *
 * @return 0 on success, -1 when no interface is registered or the
 *         configured strings are malformed/missing.
 */
int net_config_init(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_NET_NET_CONFIG_H */
