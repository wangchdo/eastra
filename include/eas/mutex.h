/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Mutex with priority inheritance
 *
 * A mutex is a binary lock with ownership tracking and priority
 * inheritance: when a higher-priority thread blocks on a mutex held
 * by a lower-priority thread, the holder's effective priority is
 * raised to that of the blocker until it releases.  Recursive locks
 * by the holder are supported via an internal count.
 *
 * @c eas_mutex_lock() may block; it is not callable from ISR context.
 */

#ifndef EAS_MUTEX_H
#define EAS_MUTEX_H

#include <stdint.h>

#include <eas/clock.h>
#include <eas/mlist.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EAS_MUTEX_NO_WAIT      ((eas_tick_t)0)
#define EAS_MUTEX_WAIT_FOREVER ((eas_tick_t) - 1)

struct eas_thread;

struct eas_mutex {
	struct mlist waiters;        /**< Threads blocked on this mutex */
	struct eas_thread *holder;   /**< Owning thread (NULL when free) */
	uint32_t lock_count;         /**< Recursive lock depth */
	uint8_t max_priority;        /**< Highest priority among waiters (0 if none) */
	struct mlist_node list_node; /**< Link in holder->mutex_list */
};

/**
 * @brief Initialize a mutex.
 *
 * @param mutex  Mutex to initialize.
 * @return 0 on success, -EINVAL on NULL.
 */
int eas_mutex_init(struct eas_mutex *mutex);

/**
 * @brief Lock the mutex, blocking until it is acquired or @p timeout elapses.
 *
 * Recursive: a thread that already holds the mutex increments the
 * lock count and returns immediately.
 *
 * @param mutex   Mutex to lock.
 * @param timeout Ticks to wait (EAS_MUTEX_NO_WAIT or EAS_MUTEX_WAIT_FOREVER).
 * @return 0 on success, -EINVAL on bad use (ISR / NO_WAIT miss /
 *         blocking while preemption is disabled), -ETIMEDOUT on
 *         timeout, -EDEADLK when a wait would be required while the
 *         scheduler is locked (eas_sched_lock) -- no other thread
 *         could run to release the mutex.
 */
int eas_mutex_lock(struct eas_mutex *mutex, eas_tick_t timeout);

/**
 * @brief Unlock the mutex.
 *
 * Decrements the lock count; when it reaches zero the mutex is
 * released, priority inheritance is undone, and one waiter is woken.
 * Only the holder may unlock.
 *
 * @param mutex Mutex to unlock.
 * @return 0 on success, -EINVAL if the caller is not the holder.
 */
int eas_mutex_unlock(struct eas_mutex *mutex);

/**
 * @brief Release a mutex whose holder is terminating (kernel-internal).
 *
 * Called by the thread exit/delete path with IRQs locked: unlinks the
 * mutex from the dying holder's list, wakes the head waiter (which
 * acquires it on its next loop iteration) and resets the mutex.
 * Priority-inheritance bookkeeping is skipped -- the holder's
 * priority no longer matters.
 *
 * @param mutex Mutex still held by the terminating thread.
 * @return true when the woken waiter outranks the current thread.
 */
bool eas_mutex_force_release(struct eas_mutex *mutex);

#ifdef __cplusplus
}
#endif

#endif /* EAS_MUTEX_H */
