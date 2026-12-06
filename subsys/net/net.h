/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Net-subsystem internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef NET_INTERNAL_H
#define NET_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

/**
 * @brief Allocate an ephemeral port (49152-65535) not bound by any
 *        TCP or UDP socket.
 *
 * Caller must hold net_lock.
 *
 * @return A free port number, or 0 if none available.
 */
uint16_t net_ephemeral_port(void);

#endif /* NET_INTERNAL_H */
