/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#include <eas/config.h>
#include <eas/kernel.h>
#include <eas/mlist.h>
#include "eas/clock.h"
#include "eas/arch.h"
#include "timer.h"

static struct mlist g_timer_list;

void ktimer_init(void)
{
	mlist_init(&g_timer_list);
}

void ktimer_process(eas_tick_t ticks)
{
	struct mlist_node *pos;

	/* Fast path: an empty list needs neither the lock nor the
	 * walk (the common tick once the scheduler delay list stopped
	 * riding a ktimer). */
	if (mlist_is_empty(&g_timer_list))
		return;

	unsigned int flag = eas_enter_critical();

	while (!mlist_is_empty(&g_timer_list)) {
		pos = mlist_peek_head(&g_timer_list);
		struct eas_timer *timer = mlist_entry(pos, struct eas_timer, node);

		if (!CLOCK_EXPIRED(timer->expire_ticks, ticks)) {
			break;
		}

		mlist_remove(pos);

		timer->fn(timer->arg);
	}
	eas_exit_critical(flag);
}

void eas_timer_init(struct eas_timer *timer, eas_timer_expire_t fn, void *arg)
{
	timer->fn = fn;
	timer->arg = arg;
	mlist_node_init(&(timer->node));
}

void eas_timer_start(struct eas_timer *timer, eas_tick_t duration)
{
	unsigned int flag = eas_enter_critical();
	timer->expire_ticks = eas_tick_get() + duration;

	if (mlist_node_in_list(&timer->node))
		mlist_remove(&timer->node);

	/* Ordered insert: walk to the first entry that expires at or
	 * after this one.  Defensive skip: if the walk ever lands on
	 * this timer's own node (a corrupted/duplicated link must
	 * never self-insert -- insert_before(self) ties the node into
	 * a self-loop and wedges every later walk). */
	struct mlist_node *pos;

	mlist_for_each(&g_timer_list, pos) {
		if (pos == &timer->node)
			continue;
		struct eas_timer *t = mlist_entry(pos, struct eas_timer, node);
		if (CLOCK_EXPIRED(timer->expire_ticks, t->expire_ticks)) {
			break;
		}
	}
	mlist_insert_before(&g_timer_list, pos, &timer->node);

	eas_exit_critical(flag);
}

void eas_timer_stop(struct eas_timer *timer)
{
	unsigned int flag = eas_enter_critical();

	if (mlist_node_in_list(&timer->node))
		mlist_remove(&timer->node);

	eas_exit_critical(flag);
}
