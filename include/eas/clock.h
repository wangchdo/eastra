/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Clock and time API
 *
 * The kernel maintains a monotonic tick counter driven by a hardware
 * timer.  All time values are in ticks; milliseconds conversion is
 * provided as macros so callers can pick the appropriate rounding.
 */

#ifndef EAS_CLOCK_H
#define EAS_CLOCK_H

#include <stdint.h>
#include <eas/config.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Monotonic tick count since boot. */
typedef uint32_t eas_tick_t;

#define CLOCK_EXPIRED(tick1, tick2) ((int32_t)((tick2) - (tick1)) >= 0)

/** Ticks per second, set by Kconfig. */
#define EAS_TICKS_PER_SEC CONFIG_TICKS_PER_SEC

/** Milliseconds per tick (rounded down). */
#define EAS_MS_PER_TICK (1000U / EAS_TICKS_PER_SEC)

/** Convert milliseconds to ticks (round up). */
#define EAS_MS_TO_TICKS(ms) ((eas_tick_t)(((uint64_t)(ms) * EAS_TICKS_PER_SEC + 999U) / 1000U))

/** Convert ticks to milliseconds (round down). */
#define EAS_TICKS_TO_MS(t) ((uint32_t)((eas_tick_t)(t) * 1000U / EAS_TICKS_PER_SEC))

/**
 * @brief Get the monotonic tick count since boot.
 *
 * @return Tick count.
 */
eas_tick_t eas_tick_get(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_CLOCK_H */
