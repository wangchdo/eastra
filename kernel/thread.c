/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Minimal thread implementation
 *
 * Thread lifecycle over the bitmap ready queue in sched.c; the
 * scheduling policy (preemptive FIFO / round-robin / cooperative)
 * is a Kconfig choice (see kernel/Kconfig).  Context switching and
 * stack setup are delegated to the arch layer (see <eas/arch.h>).
 */

#include <eas/config.h>
#include <eas/thread.h>
#include <eas/mm.h>
#include <eas/mutex.h>
#include <eas/arch.h>
#include <string.h>
#include "eas/clock.h"
#include "thread.h"
#include "mutex.h"
#include "sched.h"

/* ---- Reclamation bookkeeping (thread.c-private) -------------------------*/

/* Who owns the thread's memory: set at create time so exit/delete
 * know what may be freed (and the idle reaper knows what not to). */
#define EAS_THREAD_FLAG_HEAP_TCB   0x1u
#define EAS_THREAD_FLAG_HEAP_STACK 0x2u

#ifdef CONFIG_STACK_GUARD
/* Fills the guard at the low end of every thread stack.  Deliberately
 * not a value code writes on its own -- zero, 0xff and text would be
 * mistaken for an overflow far too easily. */
#define EAS_STACK_GUARD_BYTE 0xA5u
#endif

/* Threads parked by eas_thread_exit() awaiting the idle reaper. */
static struct mlist g_dead_list = MLIST_INIT(g_dead_list);

static void thread_reclaim_locked(struct eas_thread *thread, void **stack_out, bool *free_tcb_out);

/* ---- Public API ---------------------------------------------------------*/

struct eas_thread *eas_thread_create(struct eas_thread *storage, const char *name, int priority,
				     void *stack, size_t stack_size, eas_thread_entry_t entry,
				     void *arg)
{
	struct eas_thread *t;
	bool heap_tcb = (storage == NULL);
	bool heap_stack = (stack == NULL);

	if (entry == NULL || stack_size == 0)
		return NULL;
	if (priority < 0 || priority >= CONFIG_NR_PRIORITIES)
		return NULL;

#ifdef CONFIG_STACK_GUARD
	/* The guard is carved out of the stack: a stack no bigger than
	 * the guard cannot serve a thread. */
	if (stack_size <= CONFIG_STACK_GUARD_SIZE)
		return NULL;
#endif

	/* Allocate thread object if not provided.  Dynamic threads use
	 * the default kernel heap (eas_malloc family); a raw heap handle
	 * of NULL is an error at the eas_heap_* layer, not "default".
	 *
	 * Reusing caller-provided storage: detach any prior linkage and
	 * reclaim its arch context / heap stack before allocating a new
	 * stack or zeroing the TCB.  Fresh (zeroed) storage is a no-op;
	 * heap-allocated storage is uninitialized and never inspected. */
	if (storage != NULL) {
		if (storage == g_current_thread || storage == g_idle_thread)
			return NULL;
		t = storage;

		void *old_stack = NULL;
		unsigned int key = eas_enter_critical();

		ksched_detach_thread(t);
		thread_reclaim_locked(t, &old_stack, NULL);
		eas_exit_critical(key);

		if (old_stack != NULL)
			eas_free(old_stack);
	} else {
		t = eas_malloc(sizeof(*t));
		if (t == NULL)
			return NULL;
	}

	/* Allocate stack if not provided. */
	if (stack == NULL) {
		stack = eas_malloc(stack_size);
		if (stack == NULL) {
			if (heap_tcb)
				eas_free(t);
			return NULL;
		}
	}

	memset(t, 0, sizeof(*t));
	if (heap_tcb)
		t->flags |= EAS_THREAD_FLAG_HEAP_TCB;
	if (heap_stack)
		t->flags |= EAS_THREAD_FLAG_HEAP_STACK;
	t->sched_priority = (uint8_t)priority;
	t->init_priority = (uint8_t)priority;
	t->stack_base = stack;
	t->stack_size = stack_size;
	t->entry = entry;
	t->arg = arg;

	mlist_node_init(&t->state_node);
	mlist_node_init(&t->wait_node);
	mlist_init(&t->mutex_list);

#if CONFIG_THREAD_NAME_SIZE > 0
	if (name != NULL) {
		strncpy(t->name, name, CONFIG_THREAD_NAME_SIZE);
		t->name[CONFIG_THREAD_NAME_SIZE] = '\0';
	} else {
		t->name[0] = '\0';
	}
#else
	(void)name;
#endif

#ifdef CONFIG_STACK_GUARD
	/* Paint the guard before the initial frame goes on: the frame is
	 * built at the high end of the stack, the guard sits at the low
	 * one. */
	memset(t->stack_base, EAS_STACK_GUARD_BYTE, CONFIG_STACK_GUARD_SIZE);
#endif

	/* Build the initial stack frame (arch-specific).  A NULL sp signals
	 * arch-side allocation failure (e.g. hardware CSA exhaustion). */
	arch_stack_init(t, entry, arg);
	if (t->sp == NULL) {
		if (heap_stack) {
			t->stack_base = NULL;
			t->flags &= ~EAS_THREAD_FLAG_HEAP_STACK;
			eas_free(stack);
		}
		if (heap_tcb)
			eas_free(t);
		return NULL;
	}

	/* Preemption point: ksched_add_to_ready() returns true when the new
	 * thread outranks the current one -- yield so it runs immediately.
	 * Skipped during early boot (returns false when no thread is
	 * running). */
	unsigned int ready_key = eas_enter_critical();
	bool switch_required = ksched_add_to_ready(t);

	eas_exit_critical(ready_key);
	if (switch_required)
		eas_sched_yield();

	return t;
}

#ifdef CONFIG_STACK_GUARD
bool kthread_stack_overflowed(const struct eas_thread *thread)
{
	const uint8_t *guard = thread->stack_base;

	/* The stack grows down, so the guard is the first thing an
	 * overflow writes into. */
	for (size_t i = 0; i < CONFIG_STACK_GUARD_SIZE; i++) {
		if (guard[i] != EAS_STACK_GUARD_BYTE)
			return true;
	}
	return false;
}
#endif

struct eas_thread *eas_thread_current(void)
{
	return g_current_thread;
}

int eas_thread_get_priority(struct eas_thread *thread)
{
	if (thread == NULL)
		return -1;
	return thread->sched_priority;
}

bool kthread_set_effective_priority(struct eas_thread *thread, uint8_t priority)
{
	bool in_ready;
	bool switch_required = false;

	/* Re-queueing touches the ready list, so the whole check-move
	 * sequence must be atomic against the tick ISR. */
	unsigned int key = eas_enter_critical();

	in_ready = ksched_thread_is_ready(thread);
	if (in_ready)
		ksched_remove_from_ready(thread);

	thread->sched_priority = priority;

	if (in_ready)
		switch_required = ksched_add_to_ready(thread);

	eas_exit_critical(key);
	return switch_required;
}

void eas_thread_set_priority(struct eas_thread *thread, int priority)
{
	bool switch_required;

	if (thread == NULL)
		return;
	if (priority < 0 || priority >= CONFIG_NR_PRIORITIES)
		return;

	/* The base priority: what the thread runs at once nobody waits
	 * on a lock it holds.  While somebody does, it keeps running at
	 * that waiter's priority; the change reaches the holder of any
	 * lock the thread is itself waiting for (mutex.c). */
	unsigned int key = eas_enter_critical();

	thread->init_priority = (uint8_t)priority;
	switch_required = kmutex_priority_recompute(thread);
	eas_exit_critical(key);

	/* Preemption point: run immediately when the change made a ready
	 * thread outrank the current one. */
	if (switch_required)
		eas_sched_yield();
}

void eas_thread_set_name(struct eas_thread *thread, const char *name)
{
	if (thread == NULL)
		return;
#if CONFIG_THREAD_NAME_SIZE > 0
	if (name == NULL) {
		thread->name[0] = '\0';
		return;
	}
	strncpy(thread->name, name, CONFIG_THREAD_NAME_SIZE);
	thread->name[CONFIG_THREAD_NAME_SIZE] = '\0';
#else
	(void)name;
#endif
}

const char *eas_thread_get_name(struct eas_thread *thread)
{
	if (thread == NULL)
		return NULL;
#if CONFIG_THREAD_NAME_SIZE > 0
	if (thread->name[0] == '\0')
		return NULL;
	return thread->name;
#else
	/* Names compiled out: a placeholder keeps %s consumers (crash
	 * dumps) printable instead of handing them NULL. */
	return "?";
#endif
}

void *eas_thread_get_stack_base(struct eas_thread *thread)
{
	if (thread == NULL)
		return NULL;
	return thread->stack_base;
}

size_t eas_thread_get_stack_size(struct eas_thread *thread)
{
	if (thread == NULL)
		return 0;
	return thread->stack_size;
}

void *eas_thread_sp_get(const struct eas_thread *thread)
{
	if (thread == NULL)
		return NULL;
	return thread->sp;
}

void eas_thread_sp_set(struct eas_thread *thread, void *sp)
{
	if (thread == NULL)
		return;
	thread->sp = sp;
}

/* ---- Lifecycle -----------------------------------------------------------*/

/*
 * Release every mutex @p thread holds, waking one waiter per mutex
 * (the waiter acquires it on its next loop iteration).  IRQ-locked
 * by the caller.
 */
static bool thread_release_mutexes(struct eas_thread *thread)
{
	bool switch_required = false;

	while (!mlist_is_empty(&thread->mutex_list)) {
		struct mlist_node *node = mlist_peek_head(&thread->mutex_list);
		struct eas_mutex *mutex = mlist_entry(node, struct eas_mutex, list_node);

		if (eas_mutex_force_release(mutex))
			switch_required = true;
	}

	return switch_required;
}

/* Detach ownership of @p thread's arch context and heap allocations while
 * IRQ-locked so concurrent reuse/delete/reap cannot double-free or touch a
 * freshly reused static TCB.  Caller frees outside the critical section. */
static void thread_reclaim_locked(struct eas_thread *thread, void **stack_out, bool *free_tcb_out)
{
	*stack_out = NULL;
	if (free_tcb_out != NULL) {
		*free_tcb_out = (thread->flags & EAS_THREAD_FLAG_HEAP_TCB) != 0;
		thread->flags &= ~EAS_THREAD_FLAG_HEAP_TCB;
	}
	arch_thread_cleanup(thread);
	if (thread->flags & EAS_THREAD_FLAG_HEAP_STACK) {
		*stack_out = thread->stack_base;
		thread->stack_base = NULL;
		thread->flags &= ~EAS_THREAD_FLAG_HEAP_STACK;
	}
}

void kthread_reap(void)
{
	for (;;) {
		void *stack = NULL;
		bool free_tcb = false;
		unsigned int key = eas_enter_critical();
		struct mlist_node *node = mlist_remove_head(&g_dead_list);
		struct eas_thread *thread = NULL;

		if (node != NULL) {
			thread = mlist_entry(node, struct eas_thread, state_node);
			thread_reclaim_locked(thread, &stack, &free_tcb);
		}
		eas_exit_critical(key);

		if (thread == NULL)
			break;
		if (stack != NULL)
			eas_free(stack);
		if (free_tcb)
			eas_free(thread);
	}
}

void eas_thread_exit(void *retval)
{
	struct eas_thread *cur = g_current_thread;

	if (cur == NULL || cur == g_idle_thread || arch_in_isr())
		return;

	unsigned int key = eas_enter_critical();

	/* The retval is accepted for the future join() but not stored:
	 * no reader exists yet (a per-TCB slot would be dead weight
	 * until then). */
	(void)retval;
	/* Waiters on held mutexes must not reference a dead TCB. */
	thread_release_mutexes(cur);
	ksched_detach_thread(cur);
	mlist_append(&g_dead_list, &cur->state_node);

	eas_exit_critical(key);

	/* A preemption lock still held would park every future wake-up
	 * on the deferred list forever (the holder can never run to
	 * release it).  Drop it; eas_sched_unlock() may switch away
	 * here already, which is fine -- the thread is off every list. */
	while (eas_sched_locked())
		eas_sched_unlock();

	/* Switch away permanently.  On a real port this never returns:
	 * the thread is on no scheduling list, so it cannot be picked
	 * again.  (The host test stub does return; tests rely on that
	 * to keep driving the scheduler.) */
	arch_syscall_yield();
}

void eas_thread_delete(struct eas_thread *thread)
{
	if (thread == NULL || thread == g_idle_thread || arch_in_isr())
		return;

	if (thread == g_current_thread) {
		eas_thread_exit(NULL);
		return;
	}

	void *stack = NULL;
	bool free_tcb = false;
	unsigned int key = eas_enter_critical();

	/* A waiter woken from the target's mutexes may outrank us. */
	bool switch_required = thread_release_mutexes(thread);
	ksched_detach_thread(thread);
	thread_reclaim_locked(thread, &stack, &free_tcb);

	eas_exit_critical(key);

	/* The target is not running on this (single) core, so its TCB
	 * and stack are dormant and can be freed synchronously before
	 * any preemption switch. */
	if (stack != NULL)
		eas_free(stack);
	if (free_tcb)
		eas_free(thread);

	if (switch_required)
		eas_sched_yield();
}

void eas_thread_suspend(struct eas_thread *thread)
{
	if (thread == NULL || thread == g_idle_thread || arch_in_isr())
		return;

	if (thread == g_current_thread) {
		unsigned int key = eas_enter_critical();

		ksched_stop_thread(thread);
		eas_exit_critical(key);

		/* A preemption lock held by the suspending thread would
		 * deadlock the system exactly as in eas_thread_exit()
		 * (and would keep the thread parked on resume): drop it.
		 * The lock does not survive a self-suspend. */
		while (eas_sched_locked())
			eas_sched_unlock();

		/* Switch away even under a preemption lock: this stack has
		 * nothing left to execute until resume(). */
		arch_syscall_yield();
		return;
	}

	unsigned int key = eas_enter_critical();

	if (!ksched_thread_is_stopped(thread))
		ksched_stop_thread(thread);

	eas_exit_critical(key);
}

void eas_thread_resume(struct eas_thread *thread)
{
	if (thread == NULL || arch_in_isr())
		return;

	unsigned int key = eas_enter_critical();

	bool switch_required = ksched_unpark_thread(thread);

	eas_exit_critical(key);

	if (switch_required)
		eas_sched_yield();
}

void eas_thread_sleep(uint32_t ms)
{
	if (arch_in_isr() || eas_sched_locked() || g_current_thread == NULL ||
	    g_current_thread == g_idle_thread)
		return;

	eas_tick_t duration = EAS_MS_TO_TICKS(ms);
	if (duration == 0) {
		arch_syscall_yield();
		return;
	}

	unsigned int key = eas_enter_critical();
	struct eas_thread *current = g_current_thread;

	ksched_remove_from_ready(current);
	ksched_add_to_delay(current, duration);
	/* Release the lock before switching away: the kernel IRQ lock
	 * must never be held across a context switch (see sched.c). */
	eas_exit_critical(key);
	arch_syscall_yield();
}
