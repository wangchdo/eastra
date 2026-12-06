/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DNS resolver client (RFC 1035, A records only)
 */

#ifndef EAS_NET_DNS_H
#define EAS_NET_DNS_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Resolve a hostname to an IPv4 address (blocking).
 *
 * Sends a DNS A-record query to the configured server (explicit
 * CONFIG_DNS_SERVER first; the DHCP-learned server as fallback) and
 * waits up to CONFIG_DNS_TIMEOUT_MS per attempt, retrying
 * CONFIG_DNS_RETRIES times.  CNAME answers are skipped; the first
 * A record wins.
 *
 * @param name Hostname (dotted labels, e.g. "pi" or "host.example").
 * @param ip   Set to the resolved address (network byte order).
 *
 * @return 0 on success; -1 on failure (no answer, no server).
 */
int eas_dns_resolve(const char *name, uint32_t *ip);

#ifdef __cplusplus
}
#endif

#endif /* EAS_NET_DNS_H */
