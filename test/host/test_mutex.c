#include "test_host.h"
/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side unit tests for the mutex API declared in <eas/mutex.h>.
 *
 * The host scheduler stub switches g_current_thread synchronously,
 * so blocking paths are awkward to drive from a single call site.
 * Instead we stage threads as waiters manually (mirroring test_sem)
 * and focus on the paths that complete in one pass:
 *
 *   - init state
 *   - lock when free
 *   - recursive lock by the holder
 *   - unlock decrements count, releases at zero
 *   - unlock by non-holder rejected
 *   - lock NO_WAIT when held by another returns error
 *   - lock rejected from ISR context
 *   - lock rejected while preemption is disabled (-EDEADLK)
 *   - lock rejected while there is no current thread (before the
 *     scheduler starts)
 *   - unlock rejected from ISR context
 *   - priority inheritance: holder's priority raised when a higher-
 *     priority thread blocks
 *   - priority disinheritance: holder's priority restored on release
 *   - unlock wakes one staged waiter
 *   - with several waiters: the release wakes the highest-priority
 *     one, the holder answers to the waiters left queued, and a
 *     waiter that times out takes its priority back off the holder
 */

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/mutex.h>
#include <eas/sched.h>
#include <eas/thread.h>
#include <errno.h>

#include "init.h"
#include <clock.h>
#include <sched.h>

static struct eas_thread threads[4];
static char stacks[4][4096];

static void worker(void *arg)
{
	(void)arg;
}

/* ---- tests -------------------------------------------------------------- */

static void test_init_state(void)
{
	struct eas_mutex m;

	assert(eas_mutex_init(&m) == 0);
	assert(m.holder == NULL);
	assert(m.lock_count == 0);
	assert(mlist_is_empty(&m.waiters));
	assert(!mlist_node_in_list(&m.list_node));

	puts("  init OK");
}

static void test_lock_when_free(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 1);
	assert(m.holder == g_current_thread);
	assert(mlist_node_in_list(&m.list_node));

	eas_mutex_unlock(&m);
	assert(m.lock_count == 0);
	assert(m.holder == NULL);
	assert(!mlist_node_in_list(&m.list_node));

	puts("  lock/unlock when free OK");
}

static void test_recursive_lock(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 1);

	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 2);

	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 3);

	eas_mutex_unlock(&m);
	assert(m.lock_count == 2);
	assert(m.holder == g_current_thread);

	eas_mutex_unlock(&m);
	assert(m.lock_count == 1);

	eas_mutex_unlock(&m);
	assert(m.lock_count == 0);
	assert(m.holder == NULL);

	puts("  recursive lock OK");
}

static void test_unlock_by_non_holder_rejected(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	/* threads[0] holds it. */
	m.holder = &threads[0];
	m.lock_count = 1;
	mlist_prepend(&threads[0].mutex_list, &m.list_node);

	/* Current thread is not the holder. */
	assert(eas_mutex_unlock(&m) == -EINVAL);
	assert(m.lock_count == 1);
	assert(m.holder == &threads[0]);

	/* Clean up so we don't corrupt other tests. */
	mlist_remove(&m.list_node);
	m.holder = NULL;
	m.lock_count = 0;

	puts("  unlock by non-holder rejected OK");
}

static void test_lock_no_wait_when_held_by_another(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	m.holder = &threads[0];
	m.lock_count = 1;

	int ret = eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT);
	assert(ret == -EINVAL);
	assert(m.lock_count == 1);
	assert(mlist_is_empty(&m.waiters));

	m.holder = NULL;
	m.lock_count = 0;

	puts("  lock NO_WAIT when held by another OK");
}

static void test_lock_rejected_in_isr(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	eas_host_set_isr(true);
	int ret = eas_mutex_lock(&m, EAS_MUTEX_WAIT_FOREVER);
	eas_host_set_isr(false);

	assert(ret == -EINVAL);
	assert(m.lock_count == 0);
	assert(m.holder == NULL);

	puts("  lock rejected in ISR OK");
}

/* Stage a thread as if it had blocked on the mutex: pulled off the
 * ready queue and appended to the waiters list. */
static void stage_waiter(struct eas_thread *t, struct eas_mutex *m)
{
	mlist_remove(&t->state_node);
	mlist_append(&m->waiters, &t->wait_node);
}

static void test_unlock_wakes_one_waiter(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	/* Current thread holds the mutex. */
	m.holder = g_current_thread;
	m.lock_count = 1;
	mlist_prepend(&g_current_thread->mutex_list, &m.list_node);

	/* Stage two waiters. */
	stage_waiter(&threads[1], &m);
	stage_waiter(&threads[2], &m);
	assert(mlist_length(&m.waiters) == 2);

	assert(eas_mutex_unlock(&m) == 0);

	/* Mutex released: lock_count 0, holder NULL, one waiter woken. */
	assert(m.lock_count == 0);
	assert(m.holder == NULL);
	assert(ksched_thread_is_ready(&threads[1]));
	assert(!ksched_thread_is_ready(&threads[2]));
	assert(mlist_length(&m.waiters) == 1);

	/* Every kernel API must return with the (simulated)
	 * critical section released -- see arch_stub.c.  The
	 * waiter-wake paths are where a leak would hide. */
	assert(arch_irq_enabled());

	/* Clean up the remaining staged waiter. */
	mlist_remove(&threads[2].wait_node);
	ksched_add_to_ready(&threads[2]);

	puts("  unlock wakes one waiter OK");
}

/* ---- several waiters ---------------------------------------------------- *
 *
 * A release wakes one waiter; the others stay queued, and whoever
 * holds the lock from then on answers to them.  The blocking branch
 * of eas_mutex_lock() needs the context switch the host stub cannot
 * perform from one call site, so block_on() does what that branch
 * does before it yields. */

static void block_on(struct eas_thread *t, struct eas_mutex *m)
{
	if (m->holder != NULL && t->sched_priority > m->holder->sched_priority)
		eas_thread_set_priority(m->holder, t->sched_priority);
	ksched_remove_from_ready(t);
	mlist_append(&m->waiters, &t->wait_node);
	t->waiting_on = m;
}

/* The clock interrupt: advance the tick and let it wake whoever is due. */
static void tick(eas_tick_t ticks)
{
	eas_host_set_isr(true);
	kclock_tick_inc(ticks);
	ksched_tick();
	eas_host_set_isr(false);
	g_switch_target = NULL;
}

/*
 * A waiter that gives up -- here its timeout runs out in the tick --
 * takes its priority back off the holder: nobody waits any more, so
 * the holder is nobody's proxy.
 */
static void test_waiter_timeout_lifts_the_boost(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);

	/* threads[0] is low (10) and holds the mutex. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	block_on(&threads[1], &m); /* high (30), for 10 ticks */
	ksched_add_to_delay(&threads[1], 10);
	assert(threads[0].sched_priority == 30);

	tick(11);

	assert(!mlist_node_in_list(&threads[1].wait_node));
	assert(ksched_thread_is_ready(&threads[1]));
	assert(threads[0].sched_priority == 10);

	assert(eas_mutex_unlock(&m) == 0);
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  waiter timeout lifts the boost OK");
}

/*
 * The rule behind it, whichever way the queue was left: a thread that
 * takes a lock with waiters on it runs at the highest of their
 * priorities until it releases.
 */
static void test_holder_answers_to_queued_waiters(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);

	/* The lock is free, a high thread (30) is queued on it, and a
	 * medium thread (20) comes along. */
	block_on(&threads[1], &m);
	g_current_thread = &threads[2];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(threads[2].sched_priority == 30);

	assert(eas_mutex_unlock(&m) == 0);
	assert(threads[2].sched_priority == 20);
	assert(ksched_thread_is_ready(&threads[1]));
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  holder answers to queued waiters OK");
}

/*
 * A release hands the lock to the highest-priority waiter, not to the
 * oldest one: with a medium thread queued ahead of a high thread, the
 * high thread is the one woken.
 */
static void test_unlock_wakes_highest_waiter(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);

	/* threads[0] is low (10) and holds the mutex. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	block_on(&threads[2], &m); /* medium (20): queued first */
	block_on(&threads[1], &m); /* high (30): queued second */
	assert(threads[0].sched_priority == 30);

	assert(eas_mutex_unlock(&m) == 0);

	assert(ksched_thread_is_ready(&threads[1]));
	assert(!ksched_thread_is_ready(&threads[2]));
	assert(mlist_length(&m.waiters) == 1);
	assert(threads[0].sched_priority == 10);

	/* The woken high thread takes the lock, the medium thread still
	 * queued behind it, and gives it up in turn. */
	assert(g_current_thread == &threads[1]);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.holder == &threads[1]);
	assert(eas_mutex_unlock(&m) == 0);
	assert(ksched_thread_is_ready(&threads[2]));
	assert(mlist_is_empty(&m.waiters));
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  unlock wakes the highest-priority waiter OK");
}

/*
 * Before the scheduler starts there is no thread to own a lock.
 */
static void test_lock_rejected_without_current_thread(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;
	int ret;

	eas_mutex_init(&m);

	g_current_thread = NULL;
	ret = eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT);
	g_current_thread = saved;

	assert(ret == -EINVAL);
	assert(m.holder == NULL);

	puts("  lock rejected without a current thread OK");
}

static void test_unlock_rejected_in_isr(void)
{
	struct eas_mutex m;
	int ret;

	eas_mutex_init(&m);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	eas_host_set_isr(true);
	ret = eas_mutex_unlock(&m);
	eas_host_set_isr(false);

	assert(ret == -EINVAL);
	assert(m.lock_count == 1); /* still held by its owner */
	assert(eas_mutex_unlock(&m) == 0);

	puts("  unlock rejected in ISR OK");
}

static void test_lock_rejected_while_scheduler_locked(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	/* Held by another thread so a wait would be required. */
	m.holder = &threads[0];
	m.lock_count = 1;

	eas_sched_lock();
	int ret = eas_mutex_lock(&m, EAS_MUTEX_WAIT_FOREVER);
	eas_sched_unlock();

	/* Blocking with preemption disabled is rejected outright (the
	 * holder cannot run to release, and the old wait path
	 * corrupted the scheduler lists). */
	assert(ret == -EDEADLK);
	assert(mlist_is_empty(&m.waiters));
	assert(m.holder == &threads[0]);
	assert(m.lock_count == 1);
	assert(arch_irq_enabled());

	/* Recursive lock by the staged holder itself still works
	 * under the lock (completes without blocking). */
	m.holder = g_current_thread;
	eas_sched_lock();
	ret = eas_mutex_lock(&m, EAS_MUTEX_WAIT_FOREVER);
	eas_sched_unlock();
	assert(ret == 0);
	assert(m.lock_count == 2);

	puts("  lock rejected while scheduler locked OK");
}

/*
 * Priority inheritance: when a higher-priority thread blocks on a
 * mutex held by a lower-priority thread, the holder is boosted.
 *
 * The host scheduler stub can't truly block, so we drive the inherit
 * step manually: stage the holder, simulate a higher-priority blocker
 * by directly calling the inherit logic, then verify the boost and
 * the disinherit-on-release.
 */
static void test_priority_inheritance(void)
{
	struct eas_mutex m;
	eas_mutex_init(&m);

	/* threads[0] is low priority (10) and holds the mutex. */
	m.holder = &threads[0];
	m.lock_count = 1;
	mlist_prepend(&threads[0].mutex_list, &m.list_node);
	assert(threads[0].sched_priority == 10);

	/* Simulate threads[1] (priority 30, higher) blocking: the inherit
	 * step raises the holder to the blocker's priority. */
	uint8_t blocker_prio = threads[1].sched_priority; /* 30 */
	if (blocker_prio > m.holder->sched_priority)
		eas_thread_set_priority(m.holder, blocker_prio);

	assert(threads[0].sched_priority == 30);

	/* On release, disinheritance restores the holder to its base
	 * priority.  We swap g_current_thread to the holder so the real
	 * unlock path (which calls current_thread_priority_disinherit on
	 * g_current_thread) exercises the restore. */
	struct eas_thread *saved = g_current_thread;
	g_current_thread = &threads[0];
	eas_mutex_unlock(&m);
	g_current_thread = saved;

	assert(threads[0].sched_priority == threads[0].init_priority);

	puts("  priority inheritance/disinheritance OK");
}

int main(void)
{
	eas_kernel_init();

	struct eas_thread *low = eas_thread_create(&threads[0], "low", TEST_PRIO_LOW, stacks[0],
						   sizeof(stacks[0]), worker, NULL);
	struct eas_thread *high = eas_thread_create(&threads[1], "high", TEST_PRIO_HIGH, stacks[1],
						    sizeof(stacks[1]), worker, NULL);
	struct eas_thread *medium = eas_thread_create(&threads[2], "medium", TEST_PRIO_MEDIUM,
						      stacks[2], sizeof(stacks[2]), worker, NULL);
	struct eas_thread *extra = eas_thread_create(&threads[3], "extra", TEST_PRIO_EXTRA,
						     stacks[3], sizeof(stacks[3]), worker, NULL);

	assert(low != NULL);
	assert(high != NULL);
	assert(medium != NULL);
	assert(extra != NULL);

	g_current_thread = NULL;
	eas_sched_yield();
	assert(g_current_thread == high);

	test_init_state();
	test_lock_when_free();
	test_recursive_lock();
	test_unlock_by_non_holder_rejected();
	test_lock_no_wait_when_held_by_another();
	test_lock_rejected_in_isr();
	test_lock_rejected_while_scheduler_locked();
	test_unlock_wakes_one_waiter();
	test_waiter_timeout_lifts_the_boost();
	test_holder_answers_to_queued_waiters();
	test_unlock_wakes_highest_waiter();
	test_lock_rejected_without_current_thread();
	test_unlock_rejected_in_isr();
	test_priority_inheritance();

	puts("All mutex tests passed.");
	return 0;
}
