/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Event group with bit-pattern wait/set
 *
 * An event group holds a 32-bit flag word.  Threads can wait for a
 * bit pattern with AND (all bits) or OR (any bit) semantics, and
 * optionally clear the matched bits on success.  eas_event_set()
 * raises bits and wakes every waiter whose pattern is now satisfied.
 *
 * @c eas_event_wait() may block; it is not callable from ISR context.
 */

#ifndef EAS_EVENT_H
#define EAS_EVENT_H

#include <stdint.h>

#include <eas/clock.h>
#include <eas/mlist.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EAS_EVENT_NO_WAIT      ((eas_tick_t)0)
#define EAS_EVENT_WAIT_FOREVER ((eas_tick_t) - 1)

/* Option bits for eas_event_wait() / eas_event_set().
 *
 *   EAS_EVENT_AND    - wait until all of @p event_bits are set
 *   EAS_EVENT_OR     - wait until any of @p event_bits is set (default)
 *   EAS_EVENT_CLEAR  - clear the matched bits on success / after set
 *
 * The AND/OR and CLEAR selectors live in separate bit groups so they
 * can be combined, e.g. EAS_EVENT_AND | EAS_EVENT_CLEAR.
 */
#define EAS_EVENT_AND   0x02u
#define EAS_EVENT_OR    0x00u
#define EAS_EVENT_CLEAR 0x01u

struct eas_event {
	struct mlist waiters; /**< Threads blocked on this event */
	uint32_t event_flag;  /**< Current flag word */
};

/**
 * @brief Initialize an event group.
 *
 * @param event  Event group to initialize.
 * @return 0 on success, -EINVAL on NULL.
 */
int eas_event_init(struct eas_event *event);

/**
 * @brief Wait for a bit pattern.
 *
 * Blocks until @p event_bits is satisfied according to @p option:
 *   - EAS_EVENT_OR  : any of @p event_bits is set
 *   - EAS_EVENT_AND : all of @p event_bits are set
 * If EAS_EVENT_CLEAR is set, the matched bits are cleared on success.
 *
 * @param event         Event group.
 * @param event_bits    Bit pattern to wait for.
 * @param option        Combination of EAS_EVENT_AND/OR and EAS_EVENT_CLEAR.
 * @param current_event Optional out-param receiving the full flag word
 *                      at the moment of the match (before clearing).
 * @param timeout       Ticks to wait (EAS_EVENT_NO_WAIT or
 *                      EAS_EVENT_WAIT_FOREVER).
 * @return 0 on success, -EINVAL on bad use (ISR / NO_WAIT miss),
 *         -ETIMEDOUT on timeout, -EDEADLK when a wait would be
 *         required while preemption is disabled (eas_sched_lock)
 *         -- no other thread could run to set the bits.
 */
int eas_event_wait(struct eas_event *event, uint32_t event_bits, uint8_t option,
		   uint32_t *current_event, eas_tick_t timeout);

/**
 * @brief Set bits and wake satisfied waiters.
 *
 * @param event      Event group.
 * @param event_bits Bits to set (OR-in) or clear (with EAS_EVENT_AND,
 *                   which ANDs the complement).
 * @param option     EAS_EVENT_OR to set bits (default),
 *                   EAS_EVENT_AND to clear bits.
 * @return 0 on success, -EINVAL on NULL.
 */
int eas_event_set(struct eas_event *event, uint32_t event_bits, uint8_t option);

#ifdef __cplusplus
}
#endif

#endif /* EAS_EVENT_H */
