/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network stack debug logging
 *
 * When CONFIG_NET_DEBUG is enabled, NET_DBG() expands to a printk call
 * with a "net: " prefix.  When disabled, it compiles to nothing,
 * allowing verbose diagnostics to be stripped from release builds.
 */

#ifndef NET_DEBUG_INTERNAL_H
#define NET_DEBUG_INTERNAL_H

#include <eas/sys/printk.h>

#ifdef CONFIG_NET_DEBUG
#define NET_DBG(fmt, ...) printk("net: " fmt, ##__VA_ARGS__)
#else
#define NET_DBG(fmt, ...) \
	do {              \
	} while (0)
#endif

#endif /* NET_DEBUG_INTERNAL_H */
