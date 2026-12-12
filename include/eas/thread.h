/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Thread public API
 *
 * A thread is the unit of execution scheduled by the kernel.  All
 * threads share a single address space (no process concept yet).
 *
 * Priority convention: higher numeric value = higher priority.
 * 0 is the idle priority; user threads use 1..254; 255 is the
 * highest.
 *
 * Implemented:
 *
 *   eas_thread_create()          create and start a thread
 *   eas_sched_yield()           yield to other ready threads
 *   eas_thread_sleep()           sleep for milliseconds
 *   eas_thread_current()         get the running thread
 *   eas_thread_get_priority()    query priority
 *   eas_thread_set_priority()    change priority
 *   eas_thread_set_name()        set name
 *   eas_thread_get_name()        get name
 *   eas_thread_get_stack_base()  stack base for inspection
 *   eas_thread_get_stack_size()  stack size
 *   eas_thread_suspend()         pause a thread until resumed
 *   eas_thread_resume()          resume a paused thread
 *   eas_thread_exit()            terminate the calling thread
 *   eas_thread_delete()          terminate and reclaim a thread
 *
 * Threads whose entry function returns terminate themselves via
 * eas_thread_exit() (the arch entry trampoline forwards there), so
 * returning from entry is equivalent to exiting.  Heap-allocated
 * thread control blocks and stacks of exited threads are reaped by
 * the idle thread.
 */

#ifndef EAS_THREAD_H
#define EAS_THREAD_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <eas/config.h>
#include <eas/clock.h>
#include <eas/mlist.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Thread entry point signature.
 *
 *  Multiple values can be passed by bundling them into a struct.
 *
 *  @param arg  User argument (may be NULL).
 */
typedef void (*eas_thread_entry_t)(void *arg);

/** System thread priorities: the single source of truth for the
 *  kernel's own threads.  Higher = more important; ordering is
 *  idle < shell < main < net (net's comes from Kconfig).  Every
 *  value here must stay below CONFIG_NR_PRIORITIES -- the #error
 *  below turns a shrunken level count into a build break instead
 *  of a runtime create failure. */
#define EAS_THREAD_PRIO_IDLE  0
#define EAS_THREAD_PRIO_SHELL 10
#define EAS_THREAD_PRIO_MAIN  20

#if EAS_THREAD_PRIO_MAIN >= CONFIG_NR_PRIORITIES
#error "EAS_THREAD_PRIO_* must stay below CONFIG_NR_PRIORITIES"
#endif

struct eas_mutex;

struct eas_thread {
	void *sp; /* saved stack pointer (arch-owned) */
	uint8_t sched_priority;
	uint8_t init_priority;
	uint8_t flags; /* kernel-private reclamation flags (thread.c) */
#ifdef CONFIG_SCHED_RR
	uint8_t remaining_slice; /* RR only: ticks left before rotation */
#endif
#if CONFIG_THREAD_NAME_SIZE > 0
	char name[CONFIG_THREAD_NAME_SIZE + 1];
#endif
	void *stack_base;
	size_t stack_size;
	eas_thread_entry_t entry;
	void *arg;
	eas_tick_t expire_ticks;
	struct mlist_node state_node;
	struct mlist_node wait_node;
	struct mlist mutex_list;
	/** The mutex this thread is queued on, NULL otherwise: how the
	 *  scheduler finds the holder whose priority a departing waiter
	 *  carried (a timeout in the tick, a deleted thread).  No other
	 *  wait raises anyone's priority. */
	struct eas_mutex *waiting_on;
	/* Event-group wait state: meaningful only while the thread is
	 * parked on an event waiters list (eas_event_wait/set). */
	uint32_t event_flags;
	uint8_t event_option;
};

/**
 * @brief Create and start a thread.
 *
 * @param storage    Caller-provided struct eas_thread storage, or NULL
 *                   to allocate from the kernel heap.
 * @param name       Optional name (may be NULL).
 * @param priority   Scheduling priority (higher = more important).
 * @param stack      Caller-allocated stack, or NULL to heap-allocate.
 * @param stack_size Stack size in bytes.
 * @param entry      Entry function.
 * @param arg        Argument passed to entry (may be NULL).
 * @return Pointer on success, NULL on failure.
 */
struct eas_thread *eas_thread_create(struct eas_thread *storage, const char *name, int priority,
				     void *stack, size_t stack_size, eas_thread_entry_t entry,
				     void *arg);

/**
 * @brief Get the currently running thread.
 *
 * @return Pointer to the current thread (never NULL; idle thread at worst).
 */
struct eas_thread *eas_thread_current(void);

/**
 * @brief Get a thread's effective priority.
 *
 * The one the scheduler sees: the thread's own, raised to that of
 * the highest-priority thread waiting on a mutex it holds.
 *
 * @param thread  Thread handle.
 * @return Priority (higher = more important), or -1 on error.
 */
int eas_thread_get_priority(struct eas_thread *thread);

/**
 * @brief Set a thread's priority.
 *
 * This is the base priority, the one the thread runs at once nobody
 * waits on a mutex it holds: while a higher-priority thread does, the
 * thread keeps running at that one (priority inheritance) and lands
 * here at the release.  The change reaches the holder of any mutex
 * the thread is itself waiting for.
 *
 * Atomic against the scheduler; if the change makes a ready thread
 * outrank the running one, a preemption point is taken immediately.
 *
 * @param thread    Thread handle.
 * @param priority  New priority (higher = more important).
 */
void eas_thread_set_priority(struct eas_thread *thread, int priority);

/**
 * @brief Set a thread's human-readable name.
 *
 * @param thread  Thread handle.
 * @param name    Name string (copied internally; may be NULL to clear).
 */
void eas_thread_set_name(struct eas_thread *thread, const char *name);

/**
 * @brief Get a thread's name.
 *
 * @param thread  Thread handle.
 * @return Name string, or NULL if unnamed.
 */
const char *eas_thread_get_name(struct eas_thread *thread);

/**
 * @brief Get the base address of a thread's stack.
 *
 * @param thread  Thread handle.
 * @return Stack base address, or NULL on error.
 */
void *eas_thread_get_stack_base(struct eas_thread *thread);

/**
 * @brief Get a thread's stack size in bytes.
 *
 * @param thread  Thread handle.
 * @return Stack size, or 0 on error.
 */
size_t eas_thread_get_stack_size(struct eas_thread *thread);

/**
 * @brief Get the saved stack pointer of a thread.
 *
 * Mainly used by the architecture layer when switching context.
 *
 * @param thread  Thread handle.
 * @return Saved stack pointer.
 */
void *eas_thread_sp_get(const struct eas_thread *thread);

/**
 * @brief Set the saved stack pointer of a thread.
 *
 * Called by the architecture layer from @ref arch_stack_init to
 * record the initial stack pointer it just built.
 *
 * @param thread  Thread handle.
 * @param sp      Saved stack pointer.
 */
void eas_thread_sp_set(struct eas_thread *thread, void *sp);

/**
 * @brief Delete a thread.
 *
 * Terminates @p thread, removes it from all queues, releases every
 * mutex it holds (waking one waiter per mutex) and frees its
 * resources.  Deleting the current thread is allowed: it behaves
 * like @ref eas_thread_exit (the switch happens immediately; memory
 * is reclaimed later by the idle thread).
 *
 * Deleting another thread frees a heap-allocated control block and
 * stack synchronously.  For threads built on caller-provided storage
 * the memory is not freed -- the storage may be reused (e.g. passed
 * to @ref eas_thread_create again) as soon as this returns.
 *
 * Mutexes held by a deleted thread are force-released; a thread that
 * was blocked inside a kernel IPC call is simply discarded (the IPC
 * object's waiter list is healed, pending timeouts count as spent).
 *
 * Ignored (no-op) for NULL, the idle thread, or from ISR context.
 *
 * @param thread  Thread handle.
 */
void eas_thread_delete(struct eas_thread *thread);

/**
 * @brief Suspend a thread.
 *
 * Parks @p thread on the kernel stopped list: it stops running (and
 * stops occupying its IPC-wait / delay slots) until @ref
 * eas_thread_resume.  Suspending the current thread is allowed and
 * switches to the next thread immediately -- even when preemption is
 * disabled, since the suspended stack has nothing left to execute;
 * a preemption lock held by the suspending thread is dropped (it can
 * never run to release it otherwise).  Time the thread spends
 * suspended counts toward any pending IPC timeout.
 *
 * Ignored (no-op) for NULL, the idle thread, an already-suspended
 * thread, or from ISR context.
 *
 * @param thread  Thread handle.
 */
void eas_thread_suspend(struct eas_thread *thread);

/**
 * @brief Resume a suspended thread.
 *
 * Moves a thread parked by @ref eas_thread_suspend back to the ready
 * queue; preempts the caller when the resumed thread outranks it.
 * A thread that was blocked inside a kernel IPC call when suspended
 * resumes inside that call and re-evaluates its wait condition (it
 * may complete, re-block or time out).
 *
 * Ignored (no-op) for NULL, a thread that is not suspended, or from
 * ISR context.
 *
 * @param thread  Thread handle.
 */
void eas_thread_resume(struct eas_thread *thread);

/**
 * @brief Sleep for @p ms milliseconds.
 *
 * @param ms  Duration in milliseconds.
 */
void eas_thread_sleep(uint32_t ms);

/**
 * @brief Terminate the calling thread.
 *
 * Stores @p retval in the thread (readable by a future join
 * mechanism), releases every mutex the thread holds (waking one
 * waiter per mutex), parks the thread for reclamation and switches
 * away.  Does not return on target builds: the thread is on no
 * scheduling list, so it can never be picked again.  Heap-allocated
 * control blocks and stacks are freed afterwards by the idle thread.
 *
 * Called automatically when a thread's entry function returns.  Any
 * preemption lock still held is dropped on the way out (the global
 * count would otherwise park every future wake-up forever).
 *
 * Ignored (no-op) from ISR context, before the scheduler starts, or
 * for the idle thread.
 *
 * @param retval  Return value (available to a future join mechanism).
 */
void eas_thread_exit(void *retval);

#ifdef __cplusplus
}
#endif

#endif /* EAS_THREAD_H */
