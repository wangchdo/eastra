/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief UDP layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef UDP_INTERNAL_H
#define UDP_INTERNAL_H

#include <stdint.h>

#include <eas/net/net_if.h>

struct nbuf;

void udp_input(struct nbuf *nb, struct net_if *iface, uint32_t src_ip, uint32_t dst_ip);

bool udp_port_in_use(uint16_t port, uint32_t ip);

#endif /* UDP_INTERNAL_H */
