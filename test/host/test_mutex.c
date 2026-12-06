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
 *   - priority inheritance: holder's priority raised when a higher-
 *     priority thread blocks
 *   - priority disinheritance: holder's priority restored on release
 *   - unlock wakes one staged waiter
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
	test_priority_inheritance();

	puts("All mutex tests passed.");
	return 0;
}
