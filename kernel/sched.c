/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Scheduler internals
 *
 * Ready-queue management and scheduler-global state.  The ready
 * structure is a priority bitmap plus one FIFO list per priority
 * level (CONFIG_NR_PRIORITIES of them): enqueue/dequeue are O(1)
 * and picking the best thread is an O(bitmap words) highest-bit
 * scan instead of a sorted-list walk.
 *
 * The scheduling policy itself comes from Kconfig: SCHED_PRIORITY
 * (preemptive, FIFO within a priority), SCHED_RR (plus
 * equal-priority time slicing in ksched_tick) or SCHED_COOP (wake
 * -ups never preempt).  The queue code is shared by all three.
 *
 * The ready state is kept static to this translation unit so only
 * the @ref ksched_* interface can touch it.
 *
 * Ordering rule for every blocking/wake path in the kernel:
 * finish the scheduler-list surgery inside the critical section,
 * then eas_exit_critical(), and only then eas_sched_yield() /
 * arch_syscall_yield() -- the kernel IRQ lock must never be held
 * across a context switch, or the mask leaks into whatever thread
 * runs next (whose first run is not behind a paired exit, so the
 * leak poisons every later key snapshot; on the tick being gated
 * by the leaked mask that is a system deadlock -- the ARM64 boot
 * hang this rule was extracted from).  The unlocked gap between
 * registration and the switch is safe: a wake-up racing into it
 * finds the thread fully registered and readied, and the blocking
 * APIs' retry loops turn it into an immediate successful
 * re-check.  The architecture ports still clear the mask at the
 * switch itself (ARMv7-M exception exit tail, ARM64
 * arm64_exception_exit) as defense-in-depth against ordering
 * mistakes.
 */

#include <eas/config.h>
#include <eas/thread.h>
#include <eas/mlist.h>
#include <eas/arch.h>
#include <eas/fatal.h>
#include <stdbool.h>
#include <string.h>
#include "eas/clock.h"
#include "mutex.h"
#include "sched.h"

/* ---- Global state -------------------------------------------------------*/

/** Ready structure: one FIFO per priority level + a set bit per
 *  non-empty level.  Invariant: bit p is set iff g_ready_q[p] is
 *  non-empty, and a queued thread's node sits in the list matching
 *  its sched_priority (priority changes dequeue first). */
static struct mlist g_ready_q[CONFIG_NR_PRIORITIES];
static uint32_t g_ready_bitmap[(CONFIG_NR_PRIORITIES + 31) / 32];
static struct mlist g_delay_list;
/* Deferred-ready lot: threads readied while preemption is locked
 * (see ksched_add_to_ready).  Not related to eas_thread_suspend(). */
static struct mlist g_suspended_list;
/* Threads parked by eas_thread_suspend() / eas_thread_exit() until
 * eas_thread_resume() (or, for exited threads, the idle reaper)
 * picks them up. */
static struct mlist g_stopped_list;

static unsigned int g_sched_lock_count;
static unsigned int g_resched_needed;

struct eas_thread *g_current_thread;

struct eas_thread *g_idle_thread;

/**
 * @brief Next thread to switch to (set by trap handler, consumed by
 *        trap_vector.S).
 *
 * NULL means "no switch requested" -- the trap vector leaves the
 * current thread running.  Non-NULL means "switch to this thread":
 * the trap vector saves the current sp into g_current_thread->sp,
 * updates g_current_thread, and loads sp from this thread.
 */
struct eas_thread *g_switch_target;

/* ---- Ready structure primitives -----------------------------------------*/

static void ready_bit_set(unsigned int prio)
{
	g_ready_bitmap[prio >> 5] |= 1u << (prio & 31);
}

static void ready_bit_clear(unsigned int prio)
{
	g_ready_bitmap[prio >> 5] &= ~(1u << (prio & 31));
}

/** Highest occupied priority level, or CONFIG_NR_PRIORITIES when
 *  nothing is ready.  Scans the bitmap words top-down; one word is
 *  the common case (NR_PRIORITIES <= 32). */
static unsigned int ready_highest(void)
{
	for (int i = (int)(sizeof(g_ready_bitmap) / sizeof(g_ready_bitmap[0])) - 1; i >= 0; i--) {
		uint32_t w = g_ready_bitmap[i];

		if (w == 0)
			continue;
#ifdef __GNUC__
		return (unsigned int)(i * 32 + 31 - __builtin_clz(w));
#else
		unsigned int b = 31;

		while ((w & (1u << b)) == 0)
			b--;
		return (unsigned int)(i * 32 + b);
#endif
	}
	return CONFIG_NR_PRIORITIES;
}

/** Does a thread at @p prio preempt the current one?  The single
 *  preemption decision point: SCHED_COOP makes it false so wake-ups
 *  never steal the CPU (blocking paths still switch -- they yield
 *  unconditionally). */
static bool ksched_outranks(unsigned int prio)
{
#ifdef CONFIG_SCHED_COOP
	(void)prio;
	return false;
#else
	return g_current_thread != NULL && prio > g_current_thread->sched_priority;
#endif
}

/* ---- Idle thread --------------------------------------------------------*/

static struct eas_thread g_idle_tcb;
static char g_idle_stack[CONFIG_IDLE_STACK_SIZE];

static void idle_entry(void *arg)
{
	(void)arg;
	for (;;) {
		/* Wait for an interrupt (timer / external), then yield so any
		 * thread readied by the ISR gets to run.  wfi returns with
		 * interrupts enabled and the scheduler will pick the highest
		 * priority ready thread -- which is the idle thread only when
		 * there is truly nothing else to do. */
		arch_cpu_idle();
		/* Reclaim threads that exited since the last pass: their
		 * stacks cannot be freed by themselves (see eas_thread_exit),
		 * so the idle thread does it once they are dormant. */
		kthread_reap();
		eas_sched_yield();
	}
}

/* ---- Stack guard ---------------------------------------------------------*/

#ifdef CONFIG_STACK_GUARD

/* The first thread caught with its stack guard overwritten, with the
 * details copied out at that moment: the panic is raised by the tick
 * handler, and by then the thread may have exited and been reaped. */
static struct {
	char name[CONFIG_THREAD_NAME_SIZE > 0 ? CONFIG_THREAD_NAME_SIZE + 1 : 1];
	unsigned int prio;
	const uint8_t *base;
	const uint8_t *top;
} g_stack_overflow;
static bool g_stack_overflowed;

/**
 * @brief Record @p thread if its stack guard is overwritten.
 *
 * Called wherever a thread stops running on its own stack for the
 * moment: by ksched_resched() (it may be switched out right after)
 * and by ksched_tick() (for the thread the tick interrupted).  Only
 * records: reporting here would print on the stack that overflowed,
 * so the tick handler does that, on the ISR stack.
 *
 * @param thread  Thread that was running (NULL before the scheduler
 *                starts).
 */
static void stack_guard_note(struct eas_thread *thread)
{
	if (thread == NULL || g_stack_overflowed || !kthread_stack_overflowed(thread))
		return;

	g_stack_overflowed = true;
#if CONFIG_THREAD_NAME_SIZE > 0
	memcpy(g_stack_overflow.name, thread->name, sizeof(g_stack_overflow.name));
#endif
	g_stack_overflow.prio = thread->sched_priority;
	g_stack_overflow.base = thread->stack_base;
	g_stack_overflow.top = (const uint8_t *)thread->stack_base + thread->stack_size;
}

/** Stop the system over a recorded overflow.  Runs in the clock ISR.
 *  Nothing beyond an overflow can be trusted: the stack has already
 *  run into whatever lies below it. */
static eas_noreturn void stack_guard_panic(void)
{
#if CONFIG_THREAD_NAME_SIZE > 0
	const char *name = g_stack_overflow.name;
#else
	const char *name = "(unnamed)";
#endif

	eas_panic("stack overflow: thread \"%s\" (prio %u) wrote past the low end of its "
		  "stack %p-%p; give it a larger stack",
		  name, g_stack_overflow.prio, (const void *)g_stack_overflow.base,
		  (const void *)g_stack_overflow.top);
}

#endif /* CONFIG_STACK_GUARD */

/* ---- Tick ----------------------------------------------------------------*/

/* Windowed CPU-load accounting: every tick is charged to the idle
 * thread (idle) or to whoever else is running (busy); after a
 * one-second window the busy share becomes eas_cpu_load_pct()'s
 * answer.  The tick ISR is the only writer; readers sample the
 * snapshot, which is word-atomic. */
#define LOAD_WINDOW_TICKS CONFIG_TICKS_PER_SEC

static unsigned int g_load_ticks;
static unsigned int g_load_idle_ticks;
static unsigned int g_load_busy_pct;

unsigned int eas_cpu_load_pct(void)
{
	return g_load_busy_pct;
}

/** Take @p thread off the wait queue it is parked on, if any.  A
 *  mutex hears that its waiter is leaving -- after the removal, so
 *  that the waiter counts for nothing any more: the holder's boost
 *  may have answered to it (kmutex_waiter_withdraw()).  Caller holds
 *  the IRQ lock. */
static void wait_dequeue(struct eas_thread *thread)
{
	if (!mlist_node_in_list(&thread->wait_node))
		return;
	mlist_remove(&thread->wait_node);
	if (thread->waiting_on != NULL)
		kmutex_waiter_withdraw(thread);
}

/* Per-tick delay-list processing, called straight from the kernel
 * clock ISR (clock.c).  Formerly this ran through a 1-tick
 * self-rearming ktimer, which cost every tick two timer-list
 * operations and a nested IRQ lock just to end up here anyway. */
void ksched_tick(void)
{
	struct mlist_node *pos;
	struct mlist_node *tmp;
	bool switch_required = false;

#ifdef CONFIG_STACK_GUARD
	/* The thread the tick interrupted is on its stack right now; one
	 * recorded by ksched_resched() but not yet interrupted is
	 * reported from here, off its stack. */
	stack_guard_note(g_current_thread);
	if (g_stack_overflowed)
		stack_guard_panic();
#endif

	/* CPU-load accounting: a tick spent in the idle thread means
	 * nothing was ready. */
	if (g_current_thread != NULL) {
		g_load_ticks++;
		if (g_current_thread == g_idle_thread)
			g_load_idle_ticks++;
		if (g_load_ticks >= LOAD_WINDOW_TICKS) {
			g_load_busy_pct = ((LOAD_WINDOW_TICKS - g_load_idle_ticks) * 100u) /
					  LOAD_WINDOW_TICKS;
			g_load_ticks = 0;
			g_load_idle_ticks = 0;
		}
	}

#ifdef CONFIG_SCHED_RR
	/* Equal-priority time slicing: charge the running thread one
	 * tick; on expiry rotate it behind its priority peers (the
	 * resched requeue does exactly that).  Alone in its class the
	 * rotation is a no-op pick of itself. */
	if (g_current_thread != NULL && g_current_thread != g_idle_thread &&
	    --g_current_thread->remaining_slice == 0) {
		g_current_thread->remaining_slice = (uint8_t)CONFIG_TIMESLICE_TICKS;
		eas_sched_yield();
	}
#endif

	/* Fast path: most ticks wake nobody, and an empty list needs
	 * neither the counter read nor the walk. */
	if (mlist_is_empty(&g_delay_list))
		return;

	eas_tick_t cur_ticks = eas_tick_get();

	mlist_for_each_safe(&g_delay_list, pos, tmp) {
		struct eas_thread *thread = mlist_entry(pos, struct eas_thread, state_node);
		if (CLOCK_EXPIRED(thread->expire_ticks, cur_ticks)) {
			mlist_remove(&thread->state_node);

			wait_dequeue(thread);

			if (ksched_add_to_ready(thread))
				switch_required = true;
		} else {
			break;
		}
	}

	if (switch_required)
		eas_sched_yield();
}

/* ---- Init ---------------------------------------------------------------*/

void ksched_init(void)
{
	for (unsigned int p = 0; p < CONFIG_NR_PRIORITIES; p++)
		mlist_init(&g_ready_q[p]);
	for (unsigned int i = 0; i < sizeof(g_ready_bitmap) / sizeof(g_ready_bitmap[0]); i++)
		g_ready_bitmap[i] = 0;
	mlist_init(&g_delay_list);
	mlist_init(&g_suspended_list);
	mlist_init(&g_stopped_list);

	g_current_thread = NULL;
	g_idle_thread = NULL;

	/* Create the idle thread, then pull it out of the ready queue:
	 * it is returned directly by ksched_pick_next() when the queue
	 * is empty, so it must not appear in the queue itself. */
	g_idle_thread = eas_thread_create(&g_idle_tcb, "idle", EAS_THREAD_PRIO_IDLE, g_idle_stack,
					  sizeof(g_idle_stack), idle_entry, NULL);
	if (g_idle_thread != NULL)
		ksched_remove_from_ready(g_idle_thread);
}

/* ---- Ready queue --------------------------------------------------------*/

bool ksched_add_to_ready(struct eas_thread *thread)
{
	if (g_sched_lock_count > 0) {
		ksched_add_to_suspend(thread);
		return false;
	}

	/* FIFO within the priority class: append and mark the level
	 * occupied.  Fresh slice for whoever (re)enters the ready set
	 * -- with RR the runner is only requeued by expiry, yield or
	 * blocking, so this equals "full slice when you next run". */
	mlist_append(&g_ready_q[thread->sched_priority], &thread->state_node);
	ready_bit_set(thread->sched_priority);
#ifdef CONFIG_SCHED_RR
	thread->remaining_slice = (uint8_t)CONFIG_TIMESLICE_TICKS;
#endif

	return ksched_outranks(thread->sched_priority);
}

void ksched_add_to_delay(struct eas_thread *thread, eas_tick_t delay_ticks)
{
	struct mlist_node *pos;

	thread->expire_ticks = eas_tick_get() + delay_ticks;

	mlist_for_each(&g_delay_list, pos) {
		struct eas_thread *t = mlist_entry(pos, struct eas_thread, state_node);
		if (CLOCK_EXPIRED(thread->expire_ticks, t->expire_ticks))
			break;
	}
	mlist_insert_before(&g_delay_list, pos, &thread->state_node);
}

void ksched_add_to_suspend(struct eas_thread *thread)
{
	mlist_append(&g_suspended_list, &thread->state_node);
}

/** Unlink @p thread's state node from whatever scheduler list it
 *  sits on, keeping the ready bitmap consistent (a raw
 *  mlist_remove of a ready-queued node would leave the level's bit
 *  set over an empty queue, and the next pick would dereference a
 *  NULL head).  The node's owning-list pointer is authoritative,
 *  so the ready-membership test stays exact even after a priority
 *  change re-queued nothing. */
static void state_dequeue(struct eas_thread *thread)
{
	if (!mlist_node_in_list(&thread->state_node))
		return;
	if (mlist_node_in(&thread->state_node, &g_ready_q[thread->sched_priority]))
		ksched_remove_from_ready(thread);
	else
		mlist_remove(&thread->state_node);
}

bool ksched_wakeup(struct eas_thread *thread)
{
	wait_dequeue(thread);

	state_dequeue(thread);
	return ksched_add_to_ready(thread);
}

void ksched_remove_from_ready(struct eas_thread *thread)
{
	struct mlist *q = &g_ready_q[thread->sched_priority];

	mlist_remove(&thread->state_node);
	if (mlist_is_empty(q))
		ready_bit_clear(thread->sched_priority);
}

bool ksched_thread_is_ready(const struct eas_thread *thread)
{
	return mlist_node_in(&thread->state_node, &g_ready_q[thread->sched_priority]);
}

bool ksched_thread_is_delayed(const struct eas_thread *thread)
{
	return mlist_node_in(&thread->state_node, &g_delay_list);
}

bool ksched_thread_is_suspended(const struct eas_thread *thread)
{
	return mlist_node_in(&thread->state_node, &g_suspended_list);
}

bool ksched_thread_is_stopped(const struct eas_thread *thread)
{
	return mlist_node_in(&thread->state_node, &g_stopped_list);
}

void ksched_detach_thread(struct eas_thread *thread)
{
	/* Unlink from whatever the thread is currently parked on --
	 * state_dequeue resolves the owning list via the node itself
	 * (ready queue, delay list, deferred-ready lot, stopped list
	 * alike) and keeps the ready bitmap honest. */
	wait_dequeue(thread);
	state_dequeue(thread);
}

bool ksched_stop_thread(struct eas_thread *thread)
{
	bool was_current = (thread == g_current_thread);

	ksched_detach_thread(thread);
	mlist_append(&g_stopped_list, &thread->state_node);
	return was_current;
}

bool ksched_unpark_thread(struct eas_thread *thread)
{
	if (!ksched_thread_is_stopped(thread))
		return false;

	mlist_remove(&thread->state_node);
	return ksched_add_to_ready(thread);
}

struct eas_thread *ksched_pick_next(void)
{
	unsigned int prio = ready_highest();
	struct mlist_node *node;

	if (prio == CONFIG_NR_PRIORITIES)
		return g_idle_thread;

	node = mlist_peek_head(&g_ready_q[prio]);
	return mlist_entry(node, struct eas_thread, state_node);
}

void ksched_resched(void)
{
	struct eas_thread *current = g_current_thread;

#ifdef CONFIG_STACK_GUARD
	/* The last moment the running thread is known to be on its own
	 * stack: record a broken guard before it may be switched out. */
	stack_guard_note(current);
#endif

	if (current != NULL && current != g_idle_thread && ksched_thread_is_ready(current)) {
		ksched_remove_from_ready(current);
		ksched_add_to_ready(current);
	}

	struct eas_thread *next = ksched_pick_next();
	g_switch_target = (next != current) ? next : NULL;
}

void eas_sched_lock(void)
{
	unsigned int key = eas_enter_critical();
	g_sched_lock_count++;
	eas_exit_critical(key);
}

void eas_sched_unlock(void)
{
	unsigned int key = eas_enter_critical();
	bool need_resched = false;

	if (g_sched_lock_count > 0) {
		g_sched_lock_count--;
		if (g_sched_lock_count == 0) {
			if (g_resched_needed == 1) {
				g_resched_needed = 0;
				need_resched = true;
			}

			struct mlist_node *pos;
			struct mlist_node *tmp;
			mlist_for_each_safe(&g_suspended_list, pos, tmp) {
				struct eas_thread *thread =
					mlist_entry(pos, struct eas_thread, state_node);
				mlist_remove(&thread->state_node);
				if (ksched_add_to_ready(thread))
					need_resched = true;
			}
		}
	}

	eas_exit_critical(key);

	if (need_resched) {
		eas_sched_yield();
	}
}

bool eas_sched_locked(void)
{
	return g_sched_lock_count > 0;
}

void eas_sched_yield(void)
{
	if (g_sched_lock_count > 0) {
		g_resched_needed = 1;
		return;
	}

	if (arch_in_isr())
		ksched_resched();
	else
		arch_syscall_yield();
}
