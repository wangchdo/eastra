/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Mutex internals (kernel-private)
 *
 * The kernel's side of <eas/mutex.h>.  That one is the thread's view,
 * eas_mutex_lock() and eas_mutex_unlock(); the priority inheritance
 * behind them is not all mutex.c's own business, and this is how the
 * rest of the kernel takes part in it:
 *
 *   - the lock's own blocking half, on its own so that it can be
 *     driven without the context switch (kmutex_enqueue());
 *   - its test for a wait that would never end
 *     (kmutex_would_deadlock());
 *   - thread.c, reporting a changed base priority
 *     (kmutex_priority_recompute());
 *   - the scheduler, reporting a waiter that leaves its queue without
 *     the lock (kmutex_waiter_withdraw()).
 *
 * All of it is implemented in kernel/mutex.c, for the IRQ lock to be
 * held around it.
 */

#ifndef EAS_KERNEL_MUTEX_H
#define EAS_KERNEL_MUTEX_H

#include <stdbool.h>

#include <eas/mutex.h>
#include <eas/thread.h>

/**
 * @brief Queue a thread on a mutex it has to wait for.
 *
 * The first half of a blocking eas_mutex_lock(), on its own so that
 * it can be driven without the context switch that follows in the
 * lock: the priority of @p thread -- and of the waiters it carries --
 * is passed up the chain of holders, the thread leaves the ready
 * queue and joins the mutex's queue, and its waiting_on is set.
 * Caller holds the IRQ lock.
 *
 * @param mutex   The lock @p thread waits for.
 * @param thread  The would-be holder.
 */
void kmutex_enqueue(struct eas_mutex *mutex, struct eas_thread *thread);

/**
 * @brief Would a wait for @p mutex never end for @p thread?
 *
 * True when @p thread is somewhere up the chain of holders of @p
 * mutex -- each queued on a lock the next holds -- so that the lock
 * waits for a thread that waits for the caller.  Caller holds the
 * IRQ lock: the chain it walks is the one the holders and waiters
 * form.
 *
 * @param mutex   The lock @p thread is about to wait for.
 * @param thread  The would-be waiter.
 * @return true when queueing would deadlock.
 */
bool kmutex_would_deadlock(struct eas_mutex *mutex, struct eas_thread *thread);

/**
 * @brief @p thread's effective priority is stale: set it, and pass a
 * change up the chain.
 *
 * The effective priority is the highest of the thread's base priority
 * (init_priority, set it first) and of the priorities queued on the
 * mutexes it holds.  If that changes it, the holder of whatever mutex
 * @p thread is queued on is recomputed in turn, and so on up the
 * chain.  Called by eas_thread_set_priority(), by a release, and when
 * a waiter departs.  Caller holds the IRQ lock.
 *
 * @param thread  The thread whose priority may have changed.
 * @return true when the change made a ready thread outrank the
 *         current one (a preemption point for the caller).
 */
bool kmutex_priority_recompute(struct eas_thread *thread);

/**
 * @brief A mutex waiter is leaving its queue without the lock.
 *
 * Called by the scheduler (the tick on a timeout, the detach paths
 * on a deleted thread) with the IRQ lock held, for a thread whose
 * waiting_on is set: the holder of that mutex drops to the highest
 * priority still waiting on it and on every other mutex it holds.
 * Clears waiting_on.
 *
 * @param thread  The departing waiter.
 */
void kmutex_waiter_withdraw(struct eas_thread *thread);

#endif /* EAS_KERNEL_MUTEX_H */
