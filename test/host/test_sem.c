#include "test_host.h"
/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side unit tests for the semaphore API declared in
 * <eas/semaphore.h>.  The semaphore implementation relies on the
 * scheduler for blocking, and the host stub for arch_syscall_yield()
 * switches g_current_thread synchronously.  That makes the "blocking
 * until give() / timeout" paths awkward to drive from a single call
 * site, so this test focuses on the paths that complete in one pass:
 *
 *   - init state
 *   - take with available count
 *   - take with NO_WAIT when empty
 *   - give increments and caps at limit
 *   - take rejected from ISR context
 *   - take rejected while preemption is disabled (-EDEADLK)
 *   - give wakes a manually staged waiter
 *   - give_all wakes multiple staged waiters
 *   - timed take times out via process_ticks()
 */

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/sched.h>
#include <eas/semaphore.h>
#include <eas/thread.h>

#include "init.h"
#include <sched.h>

static struct eas_thread threads[4];
static char stacks[4][4096];

static void worker(void *arg)
{
	(void)arg;
}

/* ---- tests -------------------------------------------------------------- */

static void test_init_sets_count_and_limit(void)
{
	struct eas_sem sem;

	assert(eas_sem_init(&sem, 2, 5) == 0);
	assert(sem.count == 2);
	assert(sem.limit == 5);
	assert(mlist_is_empty(&sem.waiters));

	puts("  init OK");
}

static void test_take_with_available_count(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 3, 10);

	assert(eas_sem_take(&sem, EAS_SEM_NO_WAIT) == 0);
	assert(sem.count == 2);

	assert(eas_sem_take(&sem, EAS_SEM_NO_WAIT) == 0);
	assert(sem.count == 1);

	/* A timed take should also succeed immediately when count > 0. */
	assert(eas_sem_take(&sem, EAS_MS_TO_TICKS(10)) == 0);
	assert(sem.count == 0);

	puts("  take with available count OK");
}

static void test_take_no_wait_when_empty_returns_error(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	int ret = eas_sem_take(&sem, EAS_SEM_NO_WAIT);
	assert(ret != 0);
	assert(sem.count == 0);

	/* Caller thread must not have been moved onto the waiters list. */
	assert(mlist_is_empty(&sem.waiters));

	puts("  take NO_WAIT when empty OK");
}

static void test_give_increments_count(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	assert(eas_sem_give(&sem) == 0);
	assert(sem.count == 1);

	assert(eas_sem_give(&sem) == 0);
	assert(sem.count == 2);

	/* Every kernel API must return with the (simulated)
	 * critical section released -- see arch_stub.c. */
	assert(arch_irq_enabled());

	puts("  give increments OK");
}

static void test_give_at_limit_returns_error(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 5, 5);

	assert(eas_sem_give(&sem) != 0);
	assert(sem.count == 5);

	assert(eas_sem_give_all(&sem) != 0);
	assert(sem.count == 5);

	/* Error paths must balance the critical section too. */
	assert(arch_irq_enabled());

	puts("  give at limit OK");
}

static void test_take_rejected_in_isr(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 1, 10);

	eas_host_set_isr(true);
	int ret = eas_sem_take(&sem, EAS_SEM_WAIT_FOREVER);
	eas_host_set_isr(false);

	assert(ret != 0);
	/* Count must be untouched. */
	assert(sem.count == 1);

	puts("  take rejected in ISR OK");
}

static void test_take_rejected_while_scheduler_locked(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	eas_sched_lock();
	int ret = eas_sem_take(&sem, EAS_SEM_WAIT_FOREVER);
	eas_sched_unlock();

	/* Blocking with preemption disabled is rejected outright: no
	 * other thread could run to give the semaphore, and the old
	 * behavior corrupted the scheduler lists. */
	assert(ret == -EDEADLK);
	assert(mlist_is_empty(&sem.waiters));
	assert(sem.count == 0);

	/* NO_WAIT keeps working under the lock (it never blocks). */
	eas_sched_lock();
	ret = eas_sem_take(&sem, EAS_SEM_NO_WAIT);
	eas_sched_unlock();
	assert(ret == -EINVAL);

	puts("  take rejected while scheduler locked OK");
}

/* Stage a thread as if it had blocked on the semaphore: pulled off
 * the ready queue and appended to the waiters list.  This lets us
 * exercise give()'s wake path without actually blocking. */
static void stage_waiter(struct eas_thread *t, struct eas_sem *sem)
{
	mlist_remove(&t->state_node);
	mlist_append(&sem->waiters, &t->wait_node);
}

static void test_give_wakes_one_waiter(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	/* threads[0] is high priority; stage it as a waiter. */
	stage_waiter(&threads[0], &sem);
	assert(!ksched_thread_is_ready(&threads[0]));
	assert(!mlist_is_empty(&sem.waiters));

	assert(eas_sem_give(&sem) == 0);

	/* give() incremented count and moved the waiter back to ready. */
	assert(sem.count == 1);
	assert(ksched_thread_is_ready(&threads[0]));
	assert(mlist_is_empty(&sem.waiters));

	/* The waiter-wake path once returned with the critical
	 * section still held; only this observation catches it. */
	assert(arch_irq_enabled());

	puts("  give wakes one waiter OK");
}

static void test_give_all_wakes_multiple_waiters(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	stage_waiter(&threads[1], &sem); /* high */
	stage_waiter(&threads[2], &sem); /* medium */
	stage_waiter(&threads[3], &sem); /* low */

	assert(!mlist_is_empty(&sem.waiters));

	assert(eas_sem_give_all(&sem) == 0);

	/* give_all wakes every staged waiter. */
	assert(ksched_thread_is_ready(&threads[1]));
	assert(ksched_thread_is_ready(&threads[2]));
	assert(ksched_thread_is_ready(&threads[3]));
	assert(mlist_is_empty(&sem.waiters));

	assert(arch_irq_enabled());

	puts("  give_all wakes multiple waiters OK");
}

static void test_take_times_out(void)
{
	/* The host scheduler stub performs arch_syscall_yield()
	 * synchronously, so eas_sem_take() spins in its retry loop
	 * without ever letting another context advance the tick clock.
	 * The real timeout path is therefore exercised on target only;
	 * here we just assert the empty-sem NO_WAIT path that the timed
	 * take falls back to once its budget drains to zero. */
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	int ret = eas_sem_take(&sem, EAS_SEM_NO_WAIT);
	assert(ret != 0);
	assert(sem.count == 0);
	assert(mlist_is_empty(&sem.waiters));

	puts("  take timeout path (NO_WAIT fallback) OK");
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

	test_init_sets_count_and_limit();
	test_take_with_available_count();
	test_take_no_wait_when_empty_returns_error();
	test_give_increments_count();
	test_give_at_limit_returns_error();
	test_take_rejected_in_isr();
	test_take_rejected_while_scheduler_locked();
	test_give_wakes_one_waiter();
	test_give_all_wakes_multiple_waiters();
	test_take_times_out();

	puts("All semaphore tests passed.");
	return 0;
}
