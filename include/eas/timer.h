/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_TIMER_H
#define EAS_TIMER_H

#include <stdbool.h>
#include <eas/mlist.h>
#include <eas/clock.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef void (*eas_timer_expire_t)(void *arg);

struct eas_timer {
	struct mlist_node node;
	void *arg;
	eas_timer_expire_t fn;
	eas_tick_t expire_ticks;
};

void eas_timer_init(struct eas_timer *timer, eas_timer_expire_t fn, void *arg);

void eas_timer_start(struct eas_timer *timer, eas_tick_t duration);

void eas_timer_stop(struct eas_timer *timer);

#ifdef __cplusplus
}
#endif

#endif /* EAS_TIMER_H */
