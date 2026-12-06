/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Workqueue: deferred callbacks in thread context
 *
 * Kernel timers fire in the tick ISR, inside the timer list's
 * critical section (see kernel/timer.c): their callbacks must be
 * short and may only use ISR-safe APIs.  The workqueue is the
 * standard companion for anything heavier: eas_work_submit()
 * queues a callback for execution by the kernel workqueue thread,
 * where it runs in @b thread context -- it may sleep and use the
 * blocking IPC APIs (though doing so delays every other queued
 * work).
 *
 * Two flavors:
 *
 *   - struct eas_work: submit now, run soon (ISR-safe submit).
 *   - struct eas_dwork: a eas_timer plus an embedded eas_work.
 *     eas_dwork_schedule() arms the timer; its expiry (ISR) just
 *     submits the embedded work, so the actual callback still
 *     runs in thread context.  Mirrors Zephyr's k_work /
 *     k_delayed_work split.
 *
 * Coalescing: submitting an already-pending work (and scheduling
 * a dwork whose work is still queued) is a no-op -- one execution
 * per pending episode, never a duplicate queue entry.
 *
 * Cancel semantics: eas_work_cancel()/eas_dwork_cancel() stop a
 * pending episode if it has not started; a work whose fn is
 * already running cannot be stopped (cancel returns while it may
 * still be mid-flight).
 *
 * Requires CONFIG_WORKQUEUE.
 */

#ifndef EAS_WORK_H
#define EAS_WORK_H

#include <stdbool.h>

#include <eas/clock.h>
#include <eas/mlist.h>
#include <eas/timer.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immediately-deferred callback: runs on the workqueue thread. */
struct eas_work {
	struct mlist_node node; /**< Link on the pending list (kernel-private) */
	void (*fn)(void *arg);  /**< Callback, executed in thread context */
	void *arg;              /**< Argument passed to fn */
};

/** Delayed work: a timer whose expiry submits the embedded work. */
struct eas_dwork {
	struct eas_timer timer; /**< Armed by eas_dwork_schedule() */
	struct eas_work work;   /**< fn/arg live here; queued on expiry */
};

/**
 * @brief Initialize a work for submission to the workqueue.
 *
 * Must not be called on a work that is currently pending.
 *
 * @param work Work descriptor.
 * @param fn   Callback, executed in workqueue-thread context.
 * @param arg  Argument passed to fn (may be NULL).
 */
void eas_work_init(struct eas_work *work, void (*fn)(void *arg), void *arg);

/**
 * @brief Queue @p work for execution on the workqueue thread.
 *
 * Callable from any context, including ISRs and timer callbacks.
 * Submitting a work that is already pending is a no-op (one
 * execution per pending episode).
 *
 * @param work Work descriptor.
 */
void eas_work_submit(struct eas_work *work);

/**
 * @brief Test whether @p work is queued or executing.
 *
 * @param work Work descriptor.
 * @return true while the work sits on the pending list.
 */
bool eas_work_is_pending(const struct eas_work *work);

/**
 * @brief Cancel a pending @p work.
 *
 * Removes it from the queue so its fn will not run -- unless it
 * already started, in which case the callback may still be
 * mid-flight when this returns.  Callable from any context.
 *
 * @param work Work descriptor.
 */
void eas_work_cancel(struct eas_work *work);

/**
 * @brief Initialize a delayed work.
 *
 * Must not be called on a dwork that is currently pending or
 * armed.
 *
 * @param dwork Delayed work descriptor.
 * @param fn    Callback, executed in workqueue-thread context.
 * @param arg   Argument passed to fn (may be NULL).
 */
void eas_dwork_init(struct eas_dwork *dwork, void (*fn)(void *arg), void *arg);

/**
 * @brief (Re-)arm @p dwork to submit its work after @p delay ticks.
 *
 * Callable from any context, including ISRs and timer callbacks.
 * Re-arming a pending dwork restarts its delay; a work already
 * queued by an earlier expiry is not duplicated (coalescing).
 * A delay of 0 fires on the next timer pass (next tick).
 *
 * @param dwork Delayed work descriptor.
 * @param delay Ticks until the work is submitted.
 */
void eas_dwork_schedule(struct eas_dwork *dwork, eas_tick_t delay);

/**
 * @brief Cancel a delayed work.
 *
 * Stops the timer and cancels the embedded work if it is queued.
 * A callback already started cannot be stopped.  Callable from
 * any context.
 *
 * @param dwork Delayed work descriptor.
 */
void eas_dwork_cancel(struct eas_dwork *dwork);

#ifdef __cplusplus
}
#endif

#endif /* EAS_WORK_H */
