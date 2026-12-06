/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Mutex with priority inheritance
 *
 * Ported from little-os wait.c; adapted to the eastra scheduler
 * (eas_enter_critical/exit, ksched_*, mlist, eas_thread_set_priority).
 *
 * Priority inheritance:
 *   - On block, the holder's effective priority is raised to the
 *     blocker's if higher (mutexholder_priority_inherit).
 *   - On release, the holder's priority is recomputed as the max of
 *     its base priority and the max_priority of every mutex it still
 *     holds (current_thread_priority_disinherit).
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/arch.h>
#include <eas/clock.h>
#include <eas/mlist.h>
#include <eas/mutex.h>
#include <eas/thread.h>
#include <sched.h>

/*
 * Raise the holder's effective priority to @p new_priority if it is
 * higher than the holder's current priority.  eas_thread_set_priority()
 * already handles removing/re-inserting the thread in the ready queue,
 * so we only call it when a real change is needed.
 */
static inline void mutexholder_priority_inherit(struct eas_mutex *mutex, uint8_t new_priority)
{
	struct eas_thread *holder = mutex->holder;

	if (holder != NULL && new_priority > holder->sched_priority)
		eas_thread_set_priority(holder, new_priority);
}

/*
 * Track the highest priority among threads waiting on @p mutex; used
 * to restore the holder's priority on release.  Higher numeric value
 * = higher priority, so we keep the maximum.
 */
static inline void mutex_maxtaskpriority_update(struct eas_mutex *mutex, uint8_t priority)
{
	if (priority > mutex->max_priority)
		mutex->max_priority = priority;
}

/*
 * Restore the current thread's effective priority after releasing a
 * mutex: walk every mutex it still holds, take the highest (max)
 * max_priority among them, and fall back to the thread's base
 * priority if it holds nothing.
 */
static void current_thread_priority_disinherit(void)
{
	struct eas_thread *cur = g_current_thread;
	uint8_t priority = cur->init_priority;

	if (!mlist_is_empty(&cur->mutex_list)) {
		struct mlist_node *pos;
		mlist_for_each(&cur->mutex_list, pos) {
			struct eas_mutex *m = mlist_entry(pos, struct eas_mutex, list_node);
			if (m->max_priority > priority)
				priority = m->max_priority;
		}
	}

	if (priority != cur->sched_priority)
		eas_thread_set_priority(cur, priority);
}

static inline void mutex_reset(struct eas_mutex *mutex)
{
	mutex->lock_count = 0;
	mutex->max_priority = 0;
	mutex->holder = NULL;
	mlist_node_init(&mutex->list_node);
}

int eas_mutex_init(struct eas_mutex *mutex)
{
	if (mutex == NULL)
		return -EINVAL;

	mlist_init(&mutex->waiters);
	mutex->holder = NULL;
	mutex->lock_count = 0;
	mutex->max_priority = 0;
	mlist_node_init(&mutex->list_node);
	return 0;
}

int eas_mutex_lock(struct eas_mutex *mutex, eas_tick_t timeout)
{
	if (mutex == NULL)
		return -EINVAL;
	if (arch_in_isr())
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;
	bool wakeup = false;
	/* Absolute deadline for the whole call.  Each re-arm sleeps for
	 * deadline - now, so a wake-up that loses the race (the mutex is
	 * released but re-taken before this thread runs) cannot
	 * double-count its elapsed time -- shrinking a relative timeout
	 * by the span since entry compounded and timed out early. */
	eas_tick_t deadline = eas_tick_get() + timeout;

	for (;;) {
		unsigned int key = eas_enter_critical();

		if (mutex->lock_count == 0) { /* mutex is free */
			mutex->lock_count = 1;
			mutex->holder = cur;
			mlist_prepend(&cur->mutex_list, &mutex->list_node);
			eas_exit_critical(key);
			return 0;
		}

		if (mutex->holder == cur) { /* recursive lock */
			mutex->lock_count++;
			eas_exit_critical(key);
			return 0;
		}

		if (EAS_MUTEX_NO_WAIT == timeout) {
			eas_exit_critical(key);
			return -EINVAL;
		}

		/* A wait under a preemption lock is a guaranteed
		 * deadlock: the yield below would only set a flag and
		 * return without switching, and the retry loop would
		 * re-unlink an already unlinked state node (list
		 * corruption).  Non-blocking successes (free mutex,
		 * recursive lock) still work under the lock. */
		if (eas_sched_locked()) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		if (wakeup && EAS_MUTEX_WAIT_FOREVER != timeout &&
		    CLOCK_EXPIRED(deadline, eas_tick_get())) {
			eas_exit_critical(key);
			return -ETIMEDOUT;
		}

		mutexholder_priority_inherit(mutex, cur->sched_priority);
		ksched_remove_from_ready(cur);
		mlist_append(&mutex->waiters, &cur->wait_node);
		mutex_maxtaskpriority_update(mutex, cur->sched_priority);
		if (EAS_MUTEX_WAIT_FOREVER != timeout)
			ksched_add_to_delay(cur, deadline - eas_tick_get());
		/* Registered: release before switching away (see sched.c). */
		eas_exit_critical(key);
		eas_sched_yield();
		wakeup = true;
	}

	return 0;
}

int eas_mutex_unlock(struct eas_mutex *mutex)
{
	if (mutex == NULL)
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;

	if (cur != mutex->holder)
		return -EINVAL;

	bool switch_required = false;
	unsigned int key = eas_enter_critical();

	mutex->lock_count--;
	if (mutex->lock_count == 0) {
		mutex->holder = NULL;
		mlist_remove(&mutex->list_node);
		current_thread_priority_disinherit();

		/* Wake one waiter (FIFO); it will acquire the mutex on its
		 * next loop iteration. */
		struct mlist_node *node = mlist_peek_head(&mutex->waiters);
		if (node != NULL) {
			struct eas_thread *thread = mlist_entry(node, struct eas_thread, wait_node);
			switch_required = ksched_wakeup(thread);
		}

		mutex_reset(mutex);
	}

	/* Release before the wake-up switch (see sched.c). */
	eas_exit_critical(key);

	if (switch_required)
		eas_sched_yield();

	return 0;
}

bool eas_mutex_force_release(struct eas_mutex *mutex)
{
	/* Only ever called (IRQ-locked, from the exit/delete path) for
	 * a mutex whose holder is terminating, so there is no
	 * disinheritance to undo for it. */
	bool switch_required = false;

	mlist_remove(&mutex->list_node);

	struct mlist_node *node = mlist_peek_head(&mutex->waiters);
	if (node != NULL) {
		struct eas_thread *thread = mlist_entry(node, struct eas_thread, wait_node);
		switch_required = ksched_wakeup(thread);
	}

	mutex_reset(mutex);
	return switch_required;
}
