/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side scheduler API tests (part of test_kernel)
 *
 * Runs on the real board under the live scheduler.  Invoked as part
 * of the "test_kernel" shell command.  Exercises the public scheduler
 * API declared in <eas/sched.h>:
 *
 *   - eas_sched_lock / eas_sched_unlock  (nestable preemption gate)
 *   - eas_sched_locked                   (state query)
 *   - eas_sched_yield                    (voluntary relinquish)
 *
 * Strategy: each sub-test spins a worker thread that records an
 * observation, the test driver manipulates scheduler state and waits
 * a bounded time for the observation, then asserts.
 *
 * Threading note: the shell task runs at priority 10.  Worker threads
 * are created at priority 15 (higher) or 10 (same) depending on what
 * each sub-test wants to prove.  Every worker parks in a long sleep
 * after recording so it can be torn down with ksched_remove_from_ready.
 */

#include <eas/thread.h>
#include <eas/clock.h>
#include <eas/sched.h>
#include <eas/sys/printk.h>

#include <stdint.h>
#include <string.h>

#include <eas/config.h>
#include <sched.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

/* Worker priorities, expressed relative to the shell thread
 * (EAS_THREAD_PRIO_SHELL): cases rely on the ordering only, and
 * the names keep new literals out of the create() calls. */
#define PRIO_ABOVE_SHELL 15
#define PRIO_AT_SHELL    EAS_THREAD_PRIO_SHELL
#define PRIO_BELOW_SHELL 5

/* Shared worker pool.  Each sub-test reuses one slot and resets the
 * context between runs; only one sub-test is active at a time, so a
 * single thread/stack pair is enough. */
static struct eas_thread g_worker;
static char g_worker_stack[2048];

struct worker_ctx {
	volatile int ran;        /* set by worker once it has run       */
	volatile int yield_seen; /* set by worker when it observes sth. */
	int id;                  /* discriminator for ordering tests    */
};

static void worker_park(void)
{
	for (;;)
		eas_thread_sleep(1000);
}

/* ---- lock / unlock basic state ----------------------------------------- */

/*
 * eas_sched_locked() must report false initially, true after one
 * lock, false again after the matching unlock.  No context switch
 * is expected here, so the test is purely state inspection.
 */
static void test_lock_unlock_state(void)
{
	bool initially_locked = eas_sched_locked();

	eas_sched_lock();
	bool locked_after_lock = eas_sched_locked();

	eas_sched_lock();
	bool still_locked_after_nested = eas_sched_locked();

	eas_sched_unlock();
	bool locked_after_one_unlock = eas_sched_locked();

	eas_sched_unlock();
	bool locked_after_full_unlock = eas_sched_locked();

	/* Clean up an accidental imbalance from a failed assert: never
	 * leave the scheduler locked across a sub-test, or every later
	 * sub-test silently breaks. */
	while (eas_sched_locked())
		eas_sched_unlock();

	TEST_ASSERT_FALSE(initially_locked, "scheduler locked at entry");
	TEST_ASSERT_TRUE(locked_after_lock, "not locked after lock()");
	TEST_ASSERT_TRUE(still_locked_after_nested, "not locked after nested lock()");
	TEST_ASSERT_TRUE(locked_after_one_unlock, "unlocked before nested unlock");
	TEST_ASSERT_FALSE(locked_after_full_unlock, "still locked after full unlock");

	printk("  lock/unlock state OK\n");
}

/* ---- lock defers a higher-priority thread ------------------------------ */

/*
 * While preemption is disabled, a newly created higher-priority
 * thread must NOT run.  It lands in the suspended list.  Once the
 * lock is released, the unlock path drains the suspended list and
 * the worker finally runs.
 */
static void high_prio_deferred_worker(void *arg)
{
	struct worker_ctx *ctx = arg;
	ctx->ran = 1;
	worker_park();
}

static void test_lock_defers_higher_priority(void)
{
	static struct worker_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));

	eas_sched_lock();

	/* Create a higher-priority worker (above the shell priority).  Under the
	 * lock it cannot preempt us; it goes to the suspended list. */
	eas_thread_create(&g_worker, "sched_hi", PRIO_ABOVE_SHELL, g_worker_stack,
			  sizeof(g_worker_stack), high_prio_deferred_worker, &ctx);

	/* Spin briefly with the lock held.  If preemption fired, the
	 * worker would have set ctx->ran already. */
	for (volatile int i = 0; i < 100000; i++)
		;

	bool ran_while_locked = ctx.ran;

	/* Releasing the lock drains the suspended list and yields; the
	 * worker should run before we regain CPU. */
	eas_sched_unlock();

	bool ran_after_unlock = ctx.ran;

	TEST_ASSERT_FALSE(ran_while_locked, "higher-prio ran while locked");
	TEST_ASSERT_TRUE(ran_after_unlock, "higher-prio did not run after unlock");

	printk("  lock defers higher-priority OK\n");

	ksched_remove_from_ready(&g_worker);
}

/* ---- yield under lock is deferred -------------------------------------- */

/*
 * eas_sched_yield() called while the scheduler is locked must NOT
 * switch out; it just sets the "resched needed" flag.  A worker at
 * our own priority that is already in the ready queue therefore
 * stays frozen until we unlock.
 */
static void yield_probe_worker(void *arg)
{
	struct worker_ctx *ctx = arg;
	ctx->yield_seen = 1;
	worker_park();
}

static void test_yield_under_lock_is_deferred(void)
{
	static struct worker_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));

	/* Create a same-priority worker.  It is ready immediately but
	 * lower-or-equal priority, so it does not preempt us; it just
	 * sits in the ready queue. */
	eas_thread_create(&g_worker, "sched_y", PRIO_AT_SHELL, g_worker_stack,
			  sizeof(g_worker_stack), yield_probe_worker, &ctx);

	eas_sched_lock();
	eas_sched_yield(); /* must NOT switch */
	bool ran = ctx.yield_seen;
	eas_sched_unlock(); /* drains + resched */

	bool ran_after = ctx.yield_seen;

	TEST_ASSERT_FALSE(ran, "yield switched out while locked");
	TEST_ASSERT_TRUE(ran_after, "deferred yield did not fire after unlock");

	printk("  yield under lock deferred OK\n");

	ksched_remove_from_ready(&g_worker);
}

/* ---- yield without lock actually switches ------------------------------ */

/*
 * With the scheduler unlocked and a same-priority worker waiting,
 * eas_sched_yield() must rotate to it.  We detect this by having
 * the worker set a flag.
 */
static void test_yield_without_lock_switches(void)
{
	static struct worker_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));

	eas_thread_create(&g_worker, "sched_y2", PRIO_AT_SHELL, g_worker_stack,
			  sizeof(g_worker_stack), yield_probe_worker, &ctx);

	/* Worker is ready at our priority.  yield() should round-robin
	 * to it; it sets the flag and parks.  When it parks (sleep) we
	 * get the CPU back.  Poll for up to 100 ms. */
	eas_sched_yield();

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(100);
	while (!ctx.yield_seen && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_sched_yield();

	TEST_ASSERT_TRUE(ctx.yield_seen, "yield did not switch to ready worker");

	printk("  yield without lock switches OK\n");

	ksched_remove_from_ready(&g_worker);
}

/* ---- nested unlock only reschedules at the outermost level ------------- */

/*
 * Lock twice, unlock once: still locked, no reschedule.  Unlock
 * again: now the reschedule fires.  We verify by checking that a
 * higher-priority worker created during the locked window only runs
 * after the SECOND unlock.
 */
static void test_nested_unlock_only_reschedules_at_zero(void)
{
	static struct worker_ctx ctx;
	memset(&ctx, 0, sizeof(ctx));

	eas_sched_lock();
	eas_sched_lock();

	eas_thread_create(&g_worker, "sched_n", PRIO_ABOVE_SHELL, g_worker_stack,
			  sizeof(g_worker_stack), high_prio_deferred_worker, &ctx);

	eas_sched_unlock();
	bool ran_after_inner_unlock = ctx.ran;

	eas_sched_unlock();
	bool ran_after_outer_unlock = ctx.ran;

	TEST_ASSERT_FALSE(ran_after_inner_unlock, "rescheduled at non-zero lock depth");
	TEST_ASSERT_TRUE(ran_after_outer_unlock, "did not reschedule at depth 0");

	printk("  nested unlock reschedules at zero OK\n");

	ksched_remove_from_ready(&g_worker);
}

/* ---- round-robin time slicing (SCHED_RR only) --------------------------- */

#ifdef CONFIG_SCHED_RR

static struct eas_thread g_rr_workers[2];
static char g_rr_stacks[2][2048];
static volatile uint32_t g_rr_counts[2];

static void rr_worker(void *arg)
{
	uintptr_t id = (uintptr_t)arg;

	for (;;)
		g_rr_counts[id]++;
}

/*
 * Two never-yielding equal-priority workers below the shell must
 * share the CPU in CONFIG_TIMESLICE_TICKS rotations: after 200 ms
 * both counters are well advanced and within a small factor of
 * each other.  Under SCHED_PRIORITY the first worker starves the
 * second forever, so this case cannot pass there -- it only
 * builds with RR.
 */
static void test_rr_shares_equal_priority(void)
{
	static const char *const names[2] = {"rr0", "rr1"};

	g_rr_counts[0] = 0;
	g_rr_counts[1] = 0;

	for (uintptr_t i = 0; i < 2; i++) {
		eas_thread_create(&g_rr_workers[i], names[i], PRIO_BELOW_SHELL, g_rr_stacks[i],
				  sizeof(g_rr_stacks[i]), rr_worker, (void *)i);
	}

	/* The workers outrank nothing but each other; the shell (above
	 * them) sleeps through the window, so all slices land on them. */
	eas_thread_sleep(200);

	uint32_t a = g_rr_counts[0];
	uint32_t b = g_rr_counts[1];
	uint32_t hi = (a > b) ? a : b;
	uint32_t lo = (a > b) ? b : a;

	for (uintptr_t i = 0; i < 2; i++)
		eas_thread_delete(&g_rr_workers[i]);

	TEST_ASSERT_TRUE(lo > 1000, "equal-priority worker starved (slices not shared)");
	TEST_ASSERT_TRUE(hi < lo * 4, "time slices grossly unfair");

	printk("  RR shares equal priority OK (a=%u b=%u)\n", a, b);
}

#endif /* CONFIG_SCHED_RR */

/* ---- suite entry ------------------------------------------------------- */

int test_sched_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_sched] running...\n");

	test_lock_unlock_state();
	test_lock_defers_higher_priority();
	test_yield_under_lock_is_deferred();
	test_yield_without_lock_switches();
	test_nested_unlock_only_reschedules_at_zero();
#ifdef CONFIG_SCHED_RR
	test_rr_shares_equal_priority();
#else
	printk("  (SCHED_RR off: time-slice case skipped)\n");
#endif

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_sched] ALL PASSED\n");
	else
		printk("[test_sched] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
