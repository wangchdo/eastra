/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Scheduler public API
 *
 * Scheduler-level operations that are not tied to a specific thread:
 * locking/unlocking preemption and querying scheduler state.
 *
 * Per-thread operations (create/suspend/resume/yield/sleep) live in
 * <eas/thread.h>.
 */

#ifndef EAS_SCHED_H
#define EAS_SCHED_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Disable preemption on the current CPU.
 *
 * Nestable.  Interrupts remain enabled.
 */
void eas_sched_lock(void);

/**
 * @brief Re-enable preemption and reschedule if needed.
 *
 * Must be paired with @ref eas_sched_lock.
 */
void eas_sched_unlock(void);

/**
 * @brief Check if the scheduler is locked on the current CPU.
 *
 * @return true if preemption is disabled, false otherwise.
 */
bool eas_sched_locked(void);

/**
 * @brief Voluntarily yield the CPU to another ready thread.
 *
 * The calling thread remains ready; the scheduler will pick the next
 * highest-priority thread to run immediately.
 */
void eas_sched_yield(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SCHED_H */
