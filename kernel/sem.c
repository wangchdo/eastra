/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#include "eas/arch.h"
#include "eas/clock.h"
#include "eas/mlist.h"
#include <eas/config.h>
#include <eas/semaphore.h>
#include <errno.h>
#include <sched.h>
#include <stdbool.h>
#include <stdint.h>

int eas_sem_init(struct eas_sem *sem, unsigned int initial_count, unsigned int limit)
{
	if (sem == NULL)
		return -EINVAL;

	mlist_init(&sem->waiters);
	sem->count = initial_count;
	sem->limit = limit;

	return 0;
}

int eas_sem_take(struct eas_sem *sem, eas_tick_t timeout)
{
	if (sem == NULL)
		return -EINVAL;
	if (arch_in_isr())
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;
	bool wakeup = false;
	/* Absolute deadline for the whole call (see eas_mutex_lock: a
	 * shrinking relative timeout double-counts wake-ups that lose
	 * the race and times out early). */
	eas_tick_t deadline = eas_tick_get() + timeout;

	for (;;) {
		unsigned int key = eas_enter_critical();

		if (sem->count > 0) {
			sem->count--;
			eas_exit_critical(key);
			return 0;
		}

		if (EAS_SEM_NO_WAIT == timeout) {
			eas_exit_critical(key);
			return -EINVAL;
		}

		/* A wait under a preemption lock cannot make progress
		 * (no other thread runs to give the semaphore) and would
		 * corrupt the scheduler lists when the yield fails to
		 * switch. */
		if (eas_sched_locked()) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		if (wakeup && EAS_SEM_WAIT_FOREVER != timeout &&
		    CLOCK_EXPIRED(deadline, eas_tick_get())) {
			eas_exit_critical(key);
			return -ETIMEDOUT;
		}

		ksched_remove_from_ready(cur);
		mlist_append(&sem->waiters, &cur->wait_node);
		if (EAS_SEM_WAIT_FOREVER != timeout) {
			ksched_add_to_delay(cur, deadline - eas_tick_get());
		}
		/* Registered: release before switching away (see sched.c). */
		eas_exit_critical(key);
		eas_sched_yield();
		wakeup = true;
	}

	return 0;
}

static int eas_sem_give_internal(struct eas_sem *sem, bool give_all)
{
	if (sem == NULL)
		return -EINVAL;

	bool switch_required = false;
	unsigned int key = eas_enter_critical();
	struct mlist *wait_list = &sem->waiters;

	if (sem->count == sem->limit) {
		eas_exit_critical(key);
		return -EINVAL;
	}

	sem->count++;
	if (mlist_is_empty(wait_list)) {
		eas_exit_critical(key);
		return 0;
	}

	if (give_all) {
		struct mlist_node *pos;
		struct mlist_node *tmp;

		mlist_for_each_safe(wait_list, pos, tmp) {
			struct eas_thread *thread = mlist_entry(pos, struct eas_thread, wait_node);
			if (ksched_wakeup(thread))
				switch_required = true;
		}
	} else {
		struct eas_thread *thread =
			mlist_entry(mlist_peek_head(wait_list), struct eas_thread, wait_node);
		switch_required = ksched_wakeup(thread);
	}

	/* The waiter-wake path used to return without this: the IRQ
	 * key leaked and interrupts stayed disabled after the first
	 * give with waiters (hidden on the host stub, fatal on
	 * target).  Release before the wake-up switch (see sched.c). */
	eas_exit_critical(key);

	if (switch_required) {
		eas_sched_yield();
	}

	return 0;
}

int eas_sem_give(struct eas_sem *sem)
{
	return eas_sem_give_internal(sem, false);
}

int eas_sem_give_all(struct eas_sem *sem)
{
	return eas_sem_give_internal(sem, true);
}
