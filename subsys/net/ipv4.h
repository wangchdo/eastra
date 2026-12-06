/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief IPv4 layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef IPV4_INTERNAL_H
#define IPV4_INTERNAL_H

#include <eas/net/net_if.h>

struct nbuf;

void ipv4_input(struct nbuf *nb, struct net_if *iface);

#endif /* IPV4_INTERNAL_H */
