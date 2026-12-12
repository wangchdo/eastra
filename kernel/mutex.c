/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Mutex with priority inheritance
 *
 * Ported from little-os wait.c; adapted to the eastra scheduler
 * (eas_enter_critical/exit, ksched_*, mlist, kthread_set_effective_priority).
 *
 * Priority inheritance answers one question for the holder of a
 * mutex: what is the highest priority waiting on it?  It is read off
 * the queue of waiters whenever it matters and never cached, because
 * waiters come and go behind this file's back -- a release wakes one
 * and leaves the rest queued, a timeout runs out in ksched_tick(),
 * a thread is deleted:
 *
 *   - A thread that blocks raises the holder to its own priority
 *     (chain_inherit()) -- and, when the holder is itself queued on
 *     another mutex, that mutex's holder too, up to a running
 *     thread: a waiter carries the priority of its own waiters.
 *   - A release hands the lock over to the waiter with the highest
 *     priority, first of its class: that thread owns it from the
 *     release on, before it runs (mutex_hand_over()).  A lock with
 *     waiters is therefore never without a holder, nobody can take
 *     it ahead of the one the queue has been waiting for, and the
 *     new holder needs no boost: the waiters left on the queue are
 *     the ones it outranks.
 *   - Whatever leaves a thread's priority stale -- its release, a
 *     waiter that goes, a change of its base priority -- has it
 *     recomputed from the queues, and a change travels up its chain
 *     (kmutex_priority_recompute()).
 *   - A waiter leaves the queue without the lock when its timeout
 *     runs out or it is being deleted; the scheduler says so
 *     (kmutex_waiter_withdraw()).
 *
 * A thread has two priorities.  The base is the one it runs at when
 * nobody waits on it (eas_thread_set_priority()); the effective one
 * is the highest of the base and of its waiters', and is the one the
 * scheduler sees (kthread_set_effective_priority()).
 *
 * A chain that closes into a cycle is a deadlock.  Inheritance cannot
 * open it: the walks end there, and a lock that would close one is
 * refused with -EDEADLK instead (kmutex_would_deadlock()).
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/arch.h>
#include <eas/clock.h>
#include <eas/mlist.h>
#include <eas/mutex.h>
#include <eas/thread.h>
#include "mutex.h"
#include "sched.h"

/** The highest priority on @p mutex's queue; 0 when nobody waits. */
static uint8_t waiters_priority(struct eas_mutex *mutex)
{
	uint8_t priority = 0;
	struct mlist_node *pos;

	mlist_for_each(&mutex->waiters, pos) {
		struct eas_thread *t = mlist_entry(pos, struct eas_thread, wait_node);

		if (t->sched_priority > priority)
			priority = t->sched_priority;
	}
	return priority;
}

/** The waiter a release hands the lock over to: the first of the
 *  highest priority. */
static struct eas_thread *waiters_head(struct eas_mutex *mutex)
{
	struct eas_thread *head = NULL;
	struct mlist_node *pos;

	mlist_for_each(&mutex->waiters, pos) {
		struct eas_thread *t = mlist_entry(pos, struct eas_thread, wait_node);

		if (head == NULL || t->sched_priority > head->sched_priority)
			head = t;
	}
	return head;
}

/** The effective priority @p holder runs at: the highest of its base
 *  and of the priorities waiting on the mutexes it holds. */
static uint8_t holder_priority(struct eas_thread *holder)
{
	uint8_t priority = holder->init_priority;
	struct mlist_node *pos;

	mlist_for_each(&holder->mutex_list, pos) {
		struct eas_mutex *m = mlist_entry(pos, struct eas_mutex, list_node);
		uint8_t waiting = waiters_priority(m);

		if (waiting > priority)
			priority = waiting;
	}
	return priority;
}

bool kmutex_priority_recompute(struct eas_thread *thread)
{
	struct eas_thread *start = thread;
	bool switch_required = false;

	for (;;) {
		uint8_t priority = holder_priority(thread);

		if (priority == thread->sched_priority)
			return switch_required;
		switch_required |= kthread_set_effective_priority(thread, priority);

		if (thread->waiting_on == NULL)
			return switch_required;
		thread = thread->waiting_on->holder;
		if (thread == NULL || thread == start)
			return switch_required;
	}
}

/**
 * @p blocker is queueing on @p mutex: its holder, and the holder of
 * the mutex that holder is queued on, and so on up to a running
 * thread, all run at least at the blocker's priority from now on --
 * which may be a waiter's own.  A holder that already runs that high
 * is left alone: nobody above it needs the blocker's priority either.
 * A chain that comes back to the blocker was refused by the lock
 * (kmutex_would_deadlock()); it ends there all the same.
 */
static void chain_inherit(struct eas_mutex *mutex, struct eas_thread *blocker)
{
	uint8_t priority = blocker->sched_priority;
	struct eas_thread *holder = mutex->holder;

	while (holder != NULL && holder != blocker && holder->sched_priority < priority) {
		kthread_set_effective_priority(holder, priority);
		if (holder->waiting_on == NULL)
			return;
		holder = holder->waiting_on->holder;
	}
}

/** The holder of the lock @p thread is queued on; NULL when @p thread
 *  queues on nobody's. */
static inline struct eas_thread *chain_next(struct eas_thread *thread)
{
	return thread->waiting_on != NULL ? thread->waiting_on->holder : NULL;
}

bool kmutex_would_deadlock(struct eas_mutex *mutex, struct eas_thread *blocker)
{
	/* Two cursors up the chain of holders, the fast one twice as
	 * fast as the other.  The fast one meets the blocker if the
	 * blocker is anywhere up the chain.  Otherwise it either runs
	 * out, at a running thread, or meets the slow one -- which it is
	 * bound to do inside a cycle, a deadlock already in place up
	 * there that the blocker is no part of.  By then it has passed
	 * every link, tail and cycle alike: from wherever it starts, it
	 * covers a whole turn of a cycle before the two meet. */
	struct eas_thread *slow = mutex->holder;
	struct eas_thread *fast = slow;

	while (fast != NULL) {
		if (fast == blocker)
			return true;
		fast = chain_next(fast);
		if (fast == NULL)
			return false;
		if (fast == blocker)
			return true;
		fast = chain_next(fast);
		slow = chain_next(slow);
		if (fast == slow)
			return false;
	}
	return false;
}

static inline void mutex_reset(struct eas_mutex *mutex)
{
	mutex->lock_count = 0;
	mutex->holder = NULL;
	mlist_node_init(&mutex->list_node);
}

/**
 * Give @p mutex, just released, over to @p thread: the waiter with
 * the highest priority.  The thread comes off the queue and is woken
 * -- out of the delay list too, if its wait had a deadline -- and
 * owns the lock from here on, before it ever runs.
 */
static bool mutex_hand_over(struct eas_mutex *mutex, struct eas_thread *thread)
{
	bool switch_required = ksched_wakeup(thread);

	mutex->lock_count = 1;
	mutex->holder = thread;
	mlist_prepend(&thread->mutex_list, &mutex->list_node);
	return switch_required;
}

int eas_mutex_init(struct eas_mutex *mutex)
{
	if (mutex == NULL)
		return -EINVAL;

	mlist_init(&mutex->waiters);
	mutex_reset(mutex);
	return 0;
}

int eas_mutex_lock(struct eas_mutex *mutex, eas_tick_t timeout)
{
	/* No thread to own a lock from an ISR or before the scheduler
	 * has started one. */
	if (mutex == NULL || arch_in_isr() || g_current_thread == NULL)
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;
	/* Absolute deadline for the whole call, so that queueing again
	 * after an interruption never restarts the clock. */
	eas_tick_t deadline = eas_tick_get() + timeout;

	for (;;) {
		unsigned int key = eas_enter_critical();

		/* A free lock has nobody queued on it: a release with
		 * waiters hands the lock over instead of freeing it. */
		if (mutex->lock_count == 0) {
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

		/* Under a preemption lock the yield below would not switch,
		 * and this thread would come back still queued and nobody
		 * the wiser.  The non-blocking successes above still work
		 * under the lock. */
		if (eas_sched_locked()) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		/* Nobody up the chain of holders could run to release this
		 * lock: waiting for it would never end. */
		if (kmutex_would_deadlock(mutex, cur)) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		kmutex_enqueue(mutex, cur);
		if (EAS_MUTEX_WAIT_FOREVER != timeout)
			ksched_add_to_delay(cur, deadline - eas_tick_get());
		/* Registered: release before switching away (see sched.c). */
		eas_exit_critical(key);
		eas_sched_yield();

		/* Back with the lock in hand: a release handed it over. */
		if (mutex->holder == cur)
			return 0;

		/* Back without it: the wait ran out -- or eas_thread_suspend()
		 * took this thread off the queue and eas_thread_resume()
		 * gave it back.  A wait with time left, or without a
		 * deadline, queues again; the clock is not restarted. */
		if (EAS_MUTEX_WAIT_FOREVER != timeout && CLOCK_EXPIRED(deadline, eas_tick_get()))
			return -ETIMEDOUT;
	}
}

int eas_mutex_unlock(struct eas_mutex *mutex)
{
	if (mutex == NULL || arch_in_isr() || g_current_thread == NULL)
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;

	if (cur != mutex->holder)
		return -EINVAL;

	bool switch_required = false;
	unsigned int key = eas_enter_critical();

	if (mutex->lock_count > 1) { /* recursive: still held */
		mutex->lock_count--;
	} else {
		mlist_remove(&mutex->list_node);
		mutex_reset(mutex);
		/* The releasing thread answers to the locks it still holds. */
		kmutex_priority_recompute(cur);

		/* The lock goes to the waiter the queue has been holding it
		 * for; the rest stay queued for whoever holds it next. */
		struct eas_thread *thread = waiters_head(mutex);

		if (thread != NULL)
			switch_required = mutex_hand_over(mutex, thread);
	}

	/* Release before the wake-up switch (see sched.c). */
	eas_exit_critical(key);

	if (switch_required)
		eas_sched_yield();

	return 0;
}

void kmutex_enqueue(struct eas_mutex *mutex, struct eas_thread *thread)
{
	chain_inherit(mutex, thread);
	ksched_remove_from_ready(thread);
	mlist_append(&mutex->waiters, &thread->wait_node);
	thread->waiting_on = mutex;
}

void kmutex_waiter_withdraw(struct eas_thread *thread)
{
	struct eas_mutex *mutex = thread->waiting_on;
	struct eas_thread *holder = mutex->holder;

	thread->waiting_on = NULL;
	/* A holder that is gone (the lock is being handed over) has
	 * nothing to answer for. */
	if (holder != NULL)
		kmutex_priority_recompute(holder);
}

bool eas_mutex_force_release(struct eas_mutex *mutex)
{
	/* Only ever called (IRQ-locked, from the exit/delete path) for
	 * a mutex whose holder is terminating: there is nothing to
	 * disinherit for it, and a waiter, if any, gets the lock as from
	 * any release. */
	bool switch_required = false;
	struct eas_thread *thread;

	mlist_remove(&mutex->list_node);
	mutex_reset(mutex);

	thread = waiters_head(mutex);
	if (thread != NULL)
		switch_required = mutex_hand_over(mutex, thread);
	return switch_required;
}
