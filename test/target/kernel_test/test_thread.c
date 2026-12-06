/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side thread / scheduler tests (part of test_kernel)
 *
 * Runs on the real board under the live scheduler and timer.  Invoked
 * as part of the "test_kernel" shell command.
 *
 * Unlike the host test (which drives the clock manually and inspects
 * scheduler state directly), this version creates worker threads that
 * observe and record outcomes, then prints PASS / FAIL lines.
 */

#include <eas/thread.h>
#include <eas/clock.h>
#include <eas/config.h>
#include <eas/mutex.h>
#include <eas/semaphore.h>
#include <eas/sys/printk.h>
#include <eas/sched.h>

#include <stdint.h>
#include <string.h>

#include <eas/kernel.h>
#include <sched.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

/* ---- sleep wakes after the requested duration -------------------------- */

/* Thread priorities for this file, relative to the shell thread
 * (EAS_THREAD_PRIO_SHELL): cases rely on the ordering only. */
#define PRIO_BG        2  /* lowest: below the shell       */
#define PRIO_WORKER    5  /* default worker under test     */
#define PRIO_SELF_SUSP 8  /* self-suspend case             */
#define PRIO_LOW       10 /* equal to the shell            */
#define PRIO_MEDIUM    20 /* above the shell               */
#define PRIO_HIGH      30 /* above MEDIUM                  */

static struct eas_thread sleep_test_thread;
static char sleep_test_stack[2048];

struct sleep_ctx {
	eas_tick_t start;
	eas_tick_t elapsed;
	volatile int done;
};

static void sleep_worker(void *arg)
{
	struct sleep_ctx *ctx = arg;

	ctx->start = eas_tick_get();
	eas_thread_sleep(50);
	ctx->elapsed = eas_tick_get() - ctx->start;
	ctx->done = 1;

	for (;;)
		eas_thread_sleep(1000);
}

static void test_sleep_wakes_after_duration(void)
{
	static struct sleep_ctx ctx;

	memset(&ctx, 0, sizeof(ctx));
	eas_thread_create(&sleep_test_thread, "sleep_t", PRIO_WORKER, sleep_test_stack,
			  sizeof(sleep_test_stack), sleep_worker, &ctx);

	/* Wait for the worker to report done (it sleeps 50ms). */
	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!ctx.done && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	eas_tick_t min_ticks = EAS_MS_TO_TICKS(50);

	TEST_ASSERT_TRUE(ctx.done, "sleep worker did not wake within 200ms");
	TEST_ASSERT_GE(ctx.elapsed, min_ticks, "sleep woke too early");

	printk("  sleep wakes after duration: elapsed=%d ticks (min %d)\n", (int)ctx.elapsed,
	       (int)min_ticks);

	ksched_remove_from_ready(&sleep_test_thread);
}

/* ---- sleep(0) yields without blocking ---------------------------------- */

static void test_sleep_zero_yields(void)
{
	eas_tick_t before = eas_tick_get();

	eas_thread_sleep(0);

	/* sleep(0) should return quickly (at most a few ticks of yield). */
	eas_tick_t elapsed = eas_tick_get() - before;
	TEST_ASSERT_LE(elapsed, 2, "sleep(0) blocked too long");

	printk("  sleep(0) yields: elapsed=%d ticks\n", (int)elapsed);
}

/* ---- priority ordering ------------------------------------------------- */

static struct eas_thread prio_threads[3];
static char prio_stacks[3][2048];

struct prio_ctx {
	int order[3];
	int idx;
};

static void prio_worker(void *arg)
{
	struct prio_ctx *ctx = arg;
	int slot = ctx->idx++;
	ctx->order[slot] = (int)(eas_thread_current() - prio_threads);

	for (;;)
		eas_thread_sleep(1000);
}

static void test_priority_ordering(void)
{
	static struct prio_ctx ctx;

	memset(&ctx, 0, sizeof(ctx));

	/* Create low (10), high (30), medium (20) -- creation order is
	 * deliberately scrambled; the scheduler must run high first.
	 * Hold the scheduler lock across creation so the preemption point
	 * in eas_thread_create() does not run a higher-priority thread
	 * before all three are ready: the test asserts the run order of
	 * fully-created threads, not interleaved creation. */
	eas_sched_lock();
	eas_thread_create(&prio_threads[2], "p_low", PRIO_LOW, prio_stacks[2],
			  sizeof(prio_stacks[2]), prio_worker, &ctx);
	eas_thread_create(&prio_threads[0], "p_high", PRIO_HIGH, prio_stacks[0],
			  sizeof(prio_stacks[0]), prio_worker, &ctx);
	eas_thread_create(&prio_threads[1], "p_medium", PRIO_MEDIUM, prio_stacks[1],
			  sizeof(prio_stacks[1]), prio_worker, &ctx);
	eas_sched_unlock();

	/* Let them run one round each. */
	eas_thread_sleep(20);

	TEST_ASSERT_EQ(ctx.order[0], 0, "high-priority did not run first");
	TEST_ASSERT_EQ(ctx.order[1], 1, "medium-priority did not run second");
	TEST_ASSERT_EQ(ctx.order[2], 2, "low-priority did not run third");

	printk("  priority ordering: %d %d %d\n", ctx.order[0], ctx.order[1], ctx.order[2]);

	for (int i = 0; i < 3; i++)
		ksched_remove_from_ready(&prio_threads[i]);
}

/* ---- lifecycle: exit / entry-return / suspend / delete ------------------ */

/*
 * These run the lifecycle APIs against the live scheduler, which the
 * host stub can only approximate: a self-exit really switches away
 * through the arch trampoline, a blocked thread really sits on an IPC
 * wait list, and a priority raise really preempts the shell thread
 * (prio 10) mid-call.
 *
 * All tests share ONE worker slot: they run strictly sequentially and
 * each test reaps its worker (delete, or the worker's own exit)
 * before the next one starts.  Reusing a static control block whose
 * previous thread exited but was not yet reaped is explicitly
 * supported by eas_thread_create(); the dormant stack of a dead
 * thread is never touched again, so the stack is reused safely too.
 */

static struct eas_thread lc_thread;
static char lc_stack[TEST_STACK_SMALL];

/* ---- explicit exit ------------------------------------------------------ */

static volatile int exit_started;

static void exit_worker(void *arg)
{
	(void)arg;
	exit_started = 1;
	eas_thread_exit((void *)(intptr_t)0x42);
	/* Never reached on target. */
	for (;;)
		;
}

static void test_thread_exit_self(void)
{
	exit_started = 0;
	eas_thread_create(&lc_thread, "exit_t", PRIO_WORKER, lc_stack, sizeof(lc_stack),
			  exit_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!exit_started && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_TRUE(exit_started, "exit worker never ran");
	/* Terminated: on no scheduling list (the exit value itself is
	 * not stored until a join() reader exists). */
	TEST_ASSERT_FALSE(ksched_thread_is_ready(&lc_thread), "exited thread still ready");
	TEST_ASSERT_FALSE(ksched_thread_is_delayed(&lc_thread), "exited thread still delayed");
	TEST_ASSERT_FALSE(ksched_thread_is_stopped(&lc_thread),
			  "exited thread parked as suspended");

	printk("  thread exit (self) OK\n");
}

/* ---- returning from entry terminates via the arch trampoline ------------ */

static volatile int return_started;

static void return_worker(void *arg)
{
	(void)arg;
	return_started = 1;
	/* Plain return -- the arch entry trampoline must forward to
	 * eas_thread_exit() and switch away. */
}

static void test_entry_return_exits(void)
{
	return_started = 0;
	eas_thread_create(&lc_thread, "ret_t", PRIO_WORKER, lc_stack, sizeof(lc_stack),
			  return_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!return_started && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	/* Give the reaper a moment, then verify the thread is gone from
	 * every queue. */
	eas_thread_sleep(30);

	TEST_ASSERT_TRUE(return_started, "return worker never ran");
	TEST_ASSERT_FALSE(ksched_thread_is_ready(&lc_thread), "returning thread still ready");
	TEST_ASSERT_FALSE(ksched_thread_is_delayed(&lc_thread), "returning thread still delayed");
	TEST_ASSERT_FALSE(ksched_thread_is_stopped(&lc_thread),
			  "returning thread parked as suspended");

	printk("  entry return terminates thread OK\n");
}

/* ---- suspend / resume / delete ------------------------------------------ */

static volatile int susp_count;

static void susp_worker(void *arg)
{
	(void)arg;
	for (;;) {
		susp_count++;
		eas_thread_sleep(10);
	}
}

static void test_suspend_resume_worker(void)
{
	susp_count = 0;
	eas_thread_create(&lc_thread, "susp_t", PRIO_WORKER, lc_stack, sizeof(lc_stack),
			  susp_worker, NULL);

	eas_thread_sleep(30);
	TEST_ASSERT_TRUE(susp_count > 0, "worker never counted");

	eas_thread_suspend(&lc_thread);
	int frozen = susp_count;
	eas_thread_sleep(50);
	TEST_ASSERT_EQ(susp_count, frozen, "suspended thread kept running");
	TEST_ASSERT_TRUE(ksched_thread_is_stopped(&lc_thread), "thread not on stopped list");

	eas_thread_resume(&lc_thread);
	TEST_ASSERT_FALSE(ksched_thread_is_stopped(&lc_thread), "resume left thread stopped");
	eas_thread_sleep(30);
	TEST_ASSERT_TRUE(susp_count > frozen, "resumed thread did not continue");

	eas_thread_delete(&lc_thread);
	TEST_ASSERT_FALSE(ksched_thread_is_ready(&lc_thread), "deleted thread still ready");

	printk("  suspend/resume/delete OK\n");
}

/* ---- self-suspend drops a held preemption lock --------------------------- */

static volatile int self_started;
static volatile int self_resumed;

static void self_suspend_worker(void *arg)
{
	(void)arg;
	self_started = 1;
	eas_sched_lock();
	eas_thread_suspend(eas_thread_current());
	/* Resumed here; the preemption lock did not survive the
	 * self-suspend (it can never be released otherwise). */
	self_resumed = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void test_suspend_self_releases_sched_lock(void)
{
	self_started = 0;
	self_resumed = 0;
	eas_thread_create(&lc_thread, "ssusp", PRIO_SELF_SUSP, lc_stack, sizeof(lc_stack),
			  self_suspend_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!self_started && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	eas_thread_sleep(10); /* let it park */

	TEST_ASSERT_TRUE(self_started, "self-suspend worker never ran");
	TEST_ASSERT_TRUE(ksched_thread_is_stopped(&lc_thread), "worker not parked");
	TEST_ASSERT_FALSE(eas_sched_locked(), "preemption lock survived the self-suspend");

	eas_thread_resume(&lc_thread);
	deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!self_resumed && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	TEST_ASSERT_TRUE(self_resumed, "worker never resumed");

	eas_thread_delete(&lc_thread);
	printk("  self-suspend drops preemption lock OK\n");
}

/* ---- delete a blocked waiter heals the IPC list -------------------------- */

static struct eas_sem delwait_sem;
static volatile int delwait_started;

static void delwait_worker(void *arg)
{
	(void)arg;
	delwait_started = 1;
	eas_sem_take(&delwait_sem, EAS_SEM_WAIT_FOREVER);
	/* Deleted while blocked; never reached. */
	for (;;)
		;
}

static void test_delete_blocked_waiter(void)
{
	delwait_started = 0;
	eas_sem_init(&delwait_sem, 0, 1);

	eas_thread_create(&lc_thread, "delw", PRIO_WORKER, lc_stack, sizeof(lc_stack),
			  delwait_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!delwait_started && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	eas_thread_sleep(10); /* let it block */

	TEST_ASSERT_FALSE(ksched_thread_is_ready(&lc_thread), "worker not blocked");

	eas_thread_delete(&lc_thread);

	TEST_ASSERT_TRUE(mlist_is_empty(&delwait_sem.waiters), "sem waiter list not healed");
	TEST_ASSERT_FALSE(ksched_thread_is_ready(&lc_thread), "deleted thread still ready");
	TEST_ASSERT_FALSE(ksched_thread_is_delayed(&lc_thread), "deleted thread still delayed");
	TEST_ASSERT_FALSE(ksched_thread_is_stopped(&lc_thread), "deleted thread still parked");

	printk("  delete blocked waiter OK\n");
}

/* ---- delete force-releases a held mutex ---------------------------------- */

static struct eas_mutex delhold_mutex;
static volatile int delhold_started;

static void delhold_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&delhold_mutex, EAS_MUTEX_WAIT_FOREVER);
	delhold_started = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void test_delete_releases_held_mutex(void)
{
	delhold_started = 0;
	eas_mutex_init(&delhold_mutex);

	eas_thread_create(&lc_thread, "delh", PRIO_WORKER, lc_stack, sizeof(lc_stack),
			  delhold_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!delhold_started && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	TEST_ASSERT_TRUE(delhold_started, "holder never ran");

	eas_thread_delete(&lc_thread);

	TEST_ASSERT_NULL(delhold_mutex.holder, "mutex still held after delete");
	TEST_ASSERT_EQ(eas_mutex_lock(&delhold_mutex, EAS_MUTEX_NO_WAIT), 0,
		       "mutex not acquirable after delete");
	eas_mutex_unlock(&delhold_mutex);

	printk("  delete releases held mutex OK\n");
}

/* ---- set_priority takes an immediate preemption point -------------------- */

/* Boost target: the top of the configured priority range, so the
 * case stays valid whatever CONFIG_NR_PRIORITIES a board picks. */
#define BOOST_PRIO (CONFIG_NR_PRIORITIES - 1)

static volatile int boost_seen;

static void boost_worker(void *arg)
{
	(void)arg;
	for (;;) {
		if (eas_thread_get_priority(eas_thread_current()) >= BOOST_PRIO) {
			boost_seen = 1;
			eas_thread_exit(NULL);
		}
		eas_sched_yield();
	}
}

static void test_set_priority_preempts(void)
{
	boost_seen = 0;
	/* Priority 2 < shell's 10: creation does not preempt; the
	 * worker yield-spins (permanently ready) while we sleep. */
	eas_thread_create(&lc_thread, "boost", PRIO_BG, lc_stack, sizeof(lc_stack), boost_worker,
			  NULL);
	eas_thread_sleep(20);
	TEST_ASSERT_EQ(boost_seen, 0, "worker observed the boost before it happened");

	/* Raising a ready thread above the caller must preempt right
	 * here: the worker notices the boost and exits before
	 * set_priority returns. */
	eas_thread_set_priority(&lc_thread, BOOST_PRIO);
	TEST_ASSERT_EQ(boost_seen, 1, "set_priority did not take the preemption point");

	printk("  set priority preempts OK\n");
}

/* ---- suite entry ------------------------------------------------------- */

int test_thread_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_thread] running...\n");

	test_sleep_wakes_after_duration();
	test_sleep_zero_yields();
	test_priority_ordering();
	test_thread_exit_self();
	test_entry_return_exits();
	test_suspend_resume_worker();
	test_suspend_self_releases_sched_lock();
	test_delete_blocked_waiter();
	test_delete_releases_held_mutex();
	test_set_priority_preempts();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_thread] ALL PASSED\n");
	else
		printk("[test_thread] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
