/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_SEMAPHORE_H
#define EAS_SEMAPHORE_H

#include <eas/clock.h>
#include <eas/mlist.h>
#include <errno.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EAS_SEM_NO_WAIT      ((eas_tick_t)0)
#define EAS_SEM_WAIT_FOREVER ((eas_tick_t) - 1)

struct eas_sem {
	struct mlist waiters;
	unsigned int count;
	unsigned int limit;
};

int eas_sem_init(struct eas_sem *sem, unsigned int initial_count, unsigned int limit);

/**
 * @brief Take a token, blocking until one is available or timeout.
 *
 * @param sem     Semaphore.
 * @param timeout Ticks to wait (EAS_SEM_NO_WAIT or EAS_SEM_WAIT_FOREVER).
 * @return 0 on success, -EINVAL on bad use (ISR / NO_WAIT miss),
 *         -ETIMEDOUT on timeout, -EDEADLK when a wait would be
 *         required while preemption is disabled (eas_sched_lock)
 *         -- no other thread could run to give the semaphore.
 */
int eas_sem_take(struct eas_sem *sem, eas_tick_t timeout);

/**
 * @brief Give one token.
 *
 * Increments the counter (capped at @p limit) and wakes the
 * longest-waiting waiter, which re-acquires the token on its next
 * take retry.  Callable from ISR context.
 *
 * @param sem Semaphore.
 * @return 0 on success, -EINVAL on NULL or when the counter is
 *         already at its limit.
 */
int eas_sem_give(struct eas_sem *sem);

/**
 * @brief Give one token and wake every waiter.
 *
 * Like eas_sem_give() for the counter; every waiter is woken and
 * re-contends for available tokens on its next take retry.
 * Callable from ISR context.
 *
 * @param sem Semaphore.
 * @return 0 on success, -EINVAL on NULL or when the counter is
 *         already at its limit.
 */
int eas_sem_give_all(struct eas_sem *sem);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SEMAPHORE_H */