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
 *   - A thread that takes a lock with waiters still queued on it --
 *     the one a release just woke, as a rule -- answers to them from
 *     its first instruction inside the critical section.
 *   - Whatever lets a holder drop -- its release, a waiter that
 *     leaves -- drops it to the highest priority still waiting on
 *     any mutex it holds, and travels up its chain in turn
 *     (holder_priority_cascade()).
 *   - A waiter leaves the queue without the lock when its timeout
 *     runs out or it is being deleted; the scheduler says so
 *     (kmutex_waiter_withdraw()).
 *
 * A chain that closes into a cycle is a deadlock: inheritance cannot
 * open it, and both walks end there.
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

/** The waiter a release wakes: the first of the highest priority. */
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

/** The priority @p holder runs at: its own, or the highest priority
 *  waiting on a mutex it holds, whichever is higher. */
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

/**
 * Drop @p holder to the priority its queues still call for and, if
 * that changed it, do the same for the holder of whatever mutex @p
 * holder is queued on: a thread waiting on a second mutex carries
 * its own waiters' priority to that mutex's holder, and so on up the
 * chain.  eas_thread_set_priority() re-queues a ready thread and
 * yields only when the change made a ready thread outrank the current
 * one, which a drop never does.
 *
 * Ends at a thread whose priority was already right -- nothing above
 * it depends on what changed -- at a running thread, and in a deadlock
 * cycle, where the walk meets its starting point or finds nothing
 * left to change.
 */
static void holder_priority_cascade(struct eas_thread *holder)
{
	struct eas_thread *start = holder;

	for (;;) {
		uint8_t priority = holder_priority(holder);

		if (priority == holder->sched_priority)
			return;
		eas_thread_set_priority(holder, priority);

		if (holder->waiting_on == NULL)
			return;
		holder = holder->waiting_on->holder;
		if (holder == NULL || holder == start)
			return;
	}
}

/**
 * @p blocker is queueing on @p mutex: its holder, and the holder of
 * the mutex that holder is queued on, and so on up to a running
 * thread, all run at least at the blocker's priority from now on --
 * which may be a waiter's own.  A holder that already runs that high
 * is left alone: nobody above it needs the blocker's priority either.
 * A chain that comes back to the blocker is a deadlock, and ends
 * there.
 */
static void chain_inherit(struct eas_mutex *mutex, struct eas_thread *blocker)
{
	uint8_t priority = blocker->sched_priority;
	struct eas_thread *holder = mutex->holder;

	while (holder != NULL && holder != blocker && holder->sched_priority < priority) {
		eas_thread_set_priority(holder, priority);
		if (holder->waiting_on == NULL)
			return;
		holder = holder->waiting_on->holder;
	}
}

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

static inline void mutex_reset(struct eas_mutex *mutex)
{
	mutex->lock_count = 0;
	mutex->holder = NULL;
	mlist_node_init(&mutex->list_node);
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
	bool wakeup = false;
	/* Absolute deadline for the whole call.  Each re-arm sleeps for
	 * deadline - now, so a wake-up that loses the race (the mutex is
	 * released but re-taken before this thread runs) cannot
	 * double-count its elapsed time -- shrinking a relative timeout
	 * by the span since entry compounded and timed out early.*/
	eas_tick_t deadline = eas_tick_get() + timeout;

	for (;;) {
		unsigned int key = eas_enter_critical();

		if (mutex->lock_count == 0) { /* mutex is free */
			mutex->lock_count = 1;
			mutex->holder = cur;
			mlist_prepend(&cur->mutex_list, &mutex->list_node);
			/* Waiters a release left queued behind the one it woke,
			 * if this is that one; whoever gets here answers to
			 * them from now on. */
			mutexholder_priority_inherit(mutex, waiters_priority(mutex));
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
		 * recursive lock) still work under the lock.*/
		if (eas_sched_locked()) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		if (wakeup && EAS_MUTEX_WAIT_FOREVER != timeout &&
		    CLOCK_EXPIRED(deadline, eas_tick_get())) {
			eas_exit_critical(key);
			return -ETIMEDOUT;
		}

		kmutex_enqueue(mutex, cur);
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
	if (mutex == NULL || arch_in_isr() || g_current_thread == NULL)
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
		holder_priority_cascade(cur);

		/* Hand the lock to the highest-priority waiter (it acquires
		 * it on its next loop iteration); the rest stay queued for
		 * whoever holds it next. */
		struct eas_thread *thread = waiters_head(mutex);

		if (thread != NULL)
			switch_required = ksched_wakeup(thread);

		mutex_reset(mutex);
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
	/* A holder that is gone (the lock is being handed on) has
	 * nothing to answer for. */
	if (holder != NULL)
		holder_priority_cascade(holder);
}

bool eas_mutex_force_release(struct eas_mutex *mutex)
{
	/* Only ever called (IRQ-locked, from the exit/delete path) for
	 * a mutex whose holder is terminating, so there is no
	 * disinheritance to undo for it: the waiters have nobody to
	 * answer to from here until one of them takes the lock. */
	bool switch_required = false;
	struct eas_thread *thread;

	mlist_remove(&mutex->list_node);
	mutex->holder = NULL;

	thread = waiters_head(mutex);
	if (thread != NULL)
		switch_required = ksched_wakeup(thread);

	mutex_reset(mutex);
	return switch_required;
}
