/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Scheduler internal interface (kernel-private)
 *
 * Ready-queue management and scheduler-global state used by the thread
 * implementation and the scheduler itself.  Public scheduler API lives
 * in <eas/sched.h>; what the mutex needs from the rest of the kernel
 * lives in "mutex.h".
 */

#ifndef EAS_KERNEL_SCHED_H
#define EAS_KERNEL_SCHED_H

#include <eas/kernel.h>
#include <eas/sched.h>
#include <eas/thread.h>
#include <stdbool.h>

/* ---- Scheduler state -----------------------------------------------------*/

/** Currently running thread (NULL before scheduler starts). */
extern struct eas_thread *g_current_thread;

/** Idle thread (always exists, lowest priority). */
extern struct eas_thread *g_idle_thread;

/**
 * @brief Next thread to switch to (set by the trap handler, consumed
 *        by the trap vector on exit).
 *
 * NULL means "stay on the current thread".  Non-NULL means "switch to
 * this thread": the trap vector saves the current sp, updates
 * g_current_thread, and loads the new sp.  The trap vector clears this
 * back to NULL after consuming it.
 */
extern struct eas_thread *g_switch_target;

/**
 * @brief Initialize scheduler data structures (ready queue, globals).
 *
 * Called from eas_kernel_init() before any thread is created.
 */
void ksched_init(void);

/**
 * @brief Per-tick delay-list processing.
 *
 * Called by the kernel clock ISR (clock.c) once per tick: wakes every
 * sleeper whose deadline has passed, in deadline order, and requests a
 * switch when one of them outranks the current thread.  Returns
 * immediately when nobody sleeps (most ticks).
 */
void ksched_tick(void);

/* ---- Ready queue ---------------------------------------------------------*/

/**
 * @brief Insert @p thread at the tail of its priority class.
 *
 * The ready structure is a priority bitmap plus one FIFO list per
 * level: O(1) enqueue, no sorted walk.  Under SCHED_RR the thread
 * re-enters with a full time slice.
 *
 * @return true when the thread outranks the current one (a
 *         preemption point for the caller) -- always false under
 *         SCHED_COOP.
 */
bool ksched_add_to_ready(struct eas_thread *thread);

void ksched_add_to_delay(struct eas_thread *thread, eas_tick_t delay_ticks);

void ksched_add_to_suspend(struct eas_thread *thread);

bool ksched_wakeup(struct eas_thread *thread);

/**
 * @brief Give @p thread a new effective priority, nothing more.
 *
 * The priority-inheritance lever (mutex.c): what the scheduler sees,
 * with a ready thread re-queued.  Neither the base priority nor the
 * thread's waiters are looked at -- eas_thread_set_priority() does
 * that on top of this.  May be called with the IRQ lock held; the
 * preemption point is then the caller's to take, or to leave to the
 * next one.
 *
 * @param thread    Thread to re-prioritise.
 * @param priority  New effective priority.
 * @return true when the change made a ready thread outrank the
 *         current one.
 */
bool kthread_set_effective_priority(struct eas_thread *thread, uint8_t priority);

/**
 * @brief Unlink @p thread from every scheduling/wait list it is on.
 *
 * One call covers the ready queue, the delay list, the deferred-ready
 * lot, the stopped list and any IPC waiters list.  The thread is left
 * on no list at all -- used by the exit/delete paths.  Caller holds
 * the IRQ lock.
 */
void ksched_detach_thread(struct eas_thread *thread);

/**
 * @brief Detach @p thread and park it on the stopped list.
 *
 * Implements eas_thread_suspend().  The thread stays there until
 * eas_thread_resume() (ksched_unpark_thread) moves it back.
 *
 * @return true if @p thread was the running thread (the caller must
 *         switch away afterwards).
 */
bool ksched_stop_thread(struct eas_thread *thread);

/**
 * @brief Move a stopped thread back to the ready queue.
 *
 * @return true when the readied thread outranks the current one (a
 *         preemption point), false if not parked.
 */
bool ksched_unpark_thread(struct eas_thread *thread);

/**
 * @brief Reclaim dead threads parked by eas_thread_exit().
 *
 * Implemented in thread.c; called from the idle thread loop.
 */
void kthread_reap(void);

/**
 * @brief Remove @p thread from the ready queue.
 */
void ksched_remove_from_ready(struct eas_thread *thread);

bool ksched_thread_is_ready(const struct eas_thread *thread);

bool ksched_thread_is_delayed(const struct eas_thread *thread);

bool ksched_thread_is_suspended(const struct eas_thread *thread);

bool ksched_thread_is_stopped(const struct eas_thread *thread);

/**
 * @brief Pick the highest-priority ready thread.
 *
 * Highest set bit of the ready bitmap, head of that level's FIFO
 * list.
 *
 * @return Best candidate, or the idle thread if the bitmap is empty.
 */
struct eas_thread *ksched_pick_next(void);

void ksched_resched(void);

#ifdef CONFIG_STACK_GUARD
/**
 * @brief Has @p thread's stack guard been overwritten?
 *
 * The guard (CONFIG_STACK_GUARD_SIZE bytes at the low end of the
 * stack) is painted when the thread is created (thread.c); anything
 * that ran the stack past its end has written into it.  The scheduler
 * asks this of the thread it reschedules and of the one each tick
 * interrupts.
 *
 * @param thread  Thread to examine.
 * @return true once any guard byte differs from the pattern.
 */
bool kthread_stack_overflowed(const struct eas_thread *thread);
#endif

#endif /* EAS_KERNEL_SCHED_H */
