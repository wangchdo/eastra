/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Periodic timer helper for the net thread
 *
 * The net thread polls a fixed set of periodic timers each iteration.
 * Each @c ntimer tracks the next expiry tick and a period; callers
 * invoke @c ntimer_expired() in their loop and, when it returns true,
 * run the timer action.  The helper is tick-based and wrap-around safe
 * via @c CLOCK_EXPIRED.
 */

#ifndef NET_TIMER_INTERNAL_H
#define NET_TIMER_INTERNAL_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/clock.h>

struct ntimer {
	eas_tick_t expired;
	eas_tick_t period;
	bool active;
};

/**
 * @brief Start (or restart) @p t with a timeout given in milliseconds.
 *
 * Records the first expiry @c ms from now.
 */
static inline void ntimer_start(struct ntimer *t, eas_tick_t timeout, eas_tick_t period)
{
	t->expired = eas_tick_get() + timeout;
	t->period = period;
	t->active = true;
}

/**
 * @brief Test whether @p t has fired and re-arm it if periodic.
 *
 * @p now is the current tick count, typically sampled once by the
 * caller before looping over multiple timers (avoids a per-timer
 * hardware-timer read).  One-shot timers (period == 0) report expiry
 * once and then stay idle until re-started.
 */
static inline bool ntimer_check(struct ntimer *t)
{
	if (!t->active) {
		return false;
	}

	eas_tick_t now = eas_tick_get();
	eas_tick_t expired = t->expired;

	if (!CLOCK_EXPIRED(expired, now)) {
		return false;
	}

	if (t->period > 0) {
		t->expired = now + t->period;
	} else {
		t->active = false;
	}
	return true;
}

/**
 * @brief Ticks remaining until @p t next fires.
 *
 * Returns 0 if @p t has already expired or is a one-shot that fired
 * (caller should have handled it via ntimer_expired()).  Callers that
 * block waiting for events use the minimum remaining across their
 * timers as the upper bound on their wait.
 */
static inline eas_tick_t ntimer_remaining(const struct ntimer *t, eas_tick_t now)
{
	eas_tick_t expired = t->expired;
	if (CLOCK_EXPIRED(expired, now)) {
		return 0;
	} else {
		return (expired - now);
	}
}

#endif /* NET_TIMER_INTERNAL_H */
