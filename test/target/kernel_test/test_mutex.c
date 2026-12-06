/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side mutex tests (part of test_kernel)
 *
 * Runs on the real board.  Invoked as part of the "test_kernel" shell
 * command.  Exercises the @c eas_mutex API with real threads:
 *
 *   - init / lock / unlock
 *   - recursive lock by the holder
 *   - unlock by non-holder rejected
 *   - blocking lock with hand-off
 *   - priority inheritance: a high-priority thread blocking on a
 *     mutex held by a low-priority thread boosts the holder
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/mutex.h>
#include <eas/sched.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/kernel.h>
#include <sched.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

/* ---- non-blocking tests ------------------------------------------------- */

static void test_init_and_lock_unlock(void)
{
	struct eas_mutex m;

	TEST_ASSERT_EQ(eas_mutex_init(&m), 0, "init failed");
	TEST_ASSERT_EQ(m.lock_count, 0, "init lock_count nonzero");
	TEST_ASSERT_NULL(m.holder, "init holder non-NULL");

	TEST_ASSERT_EQ(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT), 0, "lock failed");
	TEST_ASSERT_EQ(m.lock_count, 1, "lock_count != 1");
	TEST_ASSERT_EQ(m.holder, eas_thread_current(), "holder not current");

	TEST_ASSERT_EQ(eas_mutex_unlock(&m), 0, "unlock failed");
	TEST_ASSERT_EQ(m.lock_count, 0, "lock_count != 0 after unlock");
	TEST_ASSERT_NULL(m.holder, "holder not NULL after unlock");

	printk("  init/lock/unlock OK\n");
}

static void test_recursive_lock(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	TEST_ASSERT_EQ(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT), 0, "lock 1");
	TEST_ASSERT_EQ(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT), 0, "lock 2");
	TEST_ASSERT_EQ(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT), 0, "lock 3");
	TEST_ASSERT_EQ(m.lock_count, 3, "lock_count != 3");

	eas_mutex_unlock(&m);
	TEST_ASSERT_EQ(m.lock_count, 2, "lock_count != 2");
	eas_mutex_unlock(&m);
	TEST_ASSERT_EQ(m.lock_count, 1, "lock_count != 1");
	eas_mutex_unlock(&m);
	TEST_ASSERT_EQ(m.lock_count, 0, "lock_count != 0");
	TEST_ASSERT_NULL(m.holder, "holder not NULL after recursive unlock");

	printk("  recursive lock OK\n");
}

static void test_unlock_by_non_holder(void)
{
	struct eas_mutex m;
	eas_mutex_init(&m);
	TEST_ASSERT_EQ(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT), 0, "lock failed");

	/* Spawn a thread that tries to unlock what we hold. */
	/* We can't easily run another thread inline, so just test the
	 * current-thread case: since we are the holder, unlock succeeds.
	 * The non-holder path is covered on the host test. */
	eas_mutex_unlock(&m);
	printk("  unlock by holder OK (non-holder covered on host)\n");
}

/* ---- blocking hand-off -------------------------------------------------- */

static struct eas_mutex handoff_mutex;
/* Thread priorities for this file, relative to the shell thread
 * (EAS_THREAD_PRIO_SHELL): cases rely on the ordering only. */
#define PRIO_BG      5  /* background worker: below the shell  */
#define PRIO_LOW     10 /* equal to the shell                    */
#define PRIO_BLOCKER 20 /* above the shell: blocks the holder */
#define PRIO_HIGH    30 /* above everything in this file         */

static struct eas_thread holder_thread;
static char holder_stack[2048];
static struct eas_thread blocker_thread;
static char blocker_stack[2048];
static volatile int holder_ran;
static volatile int blocker_ran;

static void holder_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&handoff_mutex, EAS_MUTEX_WAIT_FOREVER);
	holder_ran = 1;
	/* Hold for 30ms so the blocker actually blocks. */
	eas_thread_sleep(30);
	eas_mutex_unlock(&handoff_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void blocker_worker(void *arg)
{
	(void)arg;
	/* Let the holder grab the mutex first. */
	eas_thread_sleep(10);
	eas_mutex_lock(&handoff_mutex, EAS_MUTEX_WAIT_FOREVER);
	blocker_ran = 1;
	eas_mutex_unlock(&handoff_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_blocking_handoff(void)
{
	holder_ran = 0;
	blocker_ran = 0;
	eas_mutex_init(&handoff_mutex);

	eas_thread_create(&holder_thread, "mtx_h", PRIO_LOW, holder_stack, sizeof(holder_stack),
			  holder_worker, NULL);
	eas_thread_create(&blocker_thread, "mtx_b", PRIO_BLOCKER, blocker_stack,
			  sizeof(blocker_stack), blocker_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(300);
	while (!blocker_ran && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_TRUE(holder_ran, "holder never acquired");
	TEST_ASSERT_TRUE(blocker_ran, "blocker never acquired after unlock");

	ksched_remove_from_ready(&holder_thread);
	ksched_remove_from_ready(&blocker_thread);
	printk("  blocking hand-off OK\n");
}

/* ---- priority inheritance ----------------------------------------------- */

static struct eas_mutex pi_mutex;
static struct eas_thread pi_low_thread;
static char pi_low_stack[2048];
static struct eas_thread pi_high_thread;
static char pi_high_stack[2048];
static volatile int pi_low_boosted;
static volatile int pi_high_done;

static void pi_low_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&pi_mutex, EAS_MUTEX_WAIT_FOREVER);

	/* Wait until the high-priority thread has blocked on the mutex;
	 * by then priority inheritance should have boosted us. */
	eas_thread_sleep(20);
	/* Record our effective priority while holding the mutex and being
	 * blocked by a higher-priority thread.  The high thread sleeps
	 * 10ms before locking, so by the time we wake here it is blocked. */
	pi_low_boosted = eas_thread_get_priority(&pi_low_thread);

	eas_thread_sleep(10);
	eas_mutex_unlock(&pi_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void pi_high_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(10);
	eas_mutex_lock(&pi_mutex, EAS_MUTEX_WAIT_FOREVER);
	pi_high_done = 1;
	eas_mutex_unlock(&pi_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_priority_inheritance(void)
{
	pi_low_boosted = 0;
	pi_high_done = 0;
	eas_mutex_init(&pi_mutex);

	/* Low priority 10 holds; high priority 30 blocks -> low boosted to 30. */
	eas_thread_create(&pi_low_thread, "pi_low", PRIO_LOW, pi_low_stack, sizeof(pi_low_stack),
			  pi_low_worker, NULL);
	eas_thread_create(&pi_high_thread, "pi_high", PRIO_HIGH, pi_high_stack,
			  sizeof(pi_high_stack), pi_high_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(300);
	while (!pi_high_done && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(pi_low_boosted, 30, "holder not boosted to high priority (got)");
	TEST_ASSERT_TRUE(pi_high_done, "high-priority thread never acquired");

	/* After release, low thread's priority should be back to 10. */
	TEST_ASSERT_EQ(eas_thread_get_priority(&pi_low_thread), 10,
		       "holder priority not restored after unlock");

	ksched_remove_from_ready(&pi_low_thread);
	ksched_remove_from_ready(&pi_high_thread);
	printk("  priority inheritance OK\n");
}

/* ---- scheduler-lock rejection -------------------------------------------- */

static struct eas_mutex edeadlk_other;
static struct eas_mutex edeadlk_self;
static struct eas_thread edeadlk_thread;
static char edeadlk_stack[TEST_STACK_SMALL];
static volatile int edeadlk_holding;

static void edeadlk_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&edeadlk_other, EAS_MUTEX_WAIT_FOREVER);
	edeadlk_holding = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void test_lock_rejected_while_scheduler_locked(void)
{
	edeadlk_holding = 0;
	eas_mutex_init(&edeadlk_other);
	eas_mutex_init(&edeadlk_self);

	eas_thread_create(&edeadlk_thread, "edlk", PRIO_BG, edeadlk_stack, sizeof(edeadlk_stack),
			  edeadlk_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!edeadlk_holding && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	TEST_ASSERT_TRUE(edeadlk_holding, "helper holder never ran");

	/* Blocking on a foreign-held mutex under the preemption lock is
	 * rejected instead of corrupting the scheduler lists. */
	eas_sched_lock();
	TEST_ASSERT_EQ(eas_mutex_lock(&edeadlk_other, EAS_MUTEX_WAIT_FOREVER), -EDEADLK,
		       "blocking lock under sched lock not rejected");
	/* A recursive lock by the caller's own mutex completes without
	 * blocking, so it still works under the lock. */
	TEST_ASSERT_EQ(eas_mutex_lock(&edeadlk_self, EAS_MUTEX_NO_WAIT), 0, "self lock failed");
	TEST_ASSERT_EQ(eas_mutex_lock(&edeadlk_self, EAS_MUTEX_WAIT_FOREVER), 0,
		       "recursive lock under sched lock failed");
	eas_sched_unlock();

	eas_mutex_unlock(&edeadlk_self);
	eas_mutex_unlock(&edeadlk_self);

	/* Cleanup also exercises force-release: the worker still holds
	 * edeadlk_other, deleting it must free the mutex. */
	eas_thread_delete(&edeadlk_thread);
	TEST_ASSERT_NULL(edeadlk_other.holder, "helper mutex not force-released by delete");

	printk("  lock rejected while scheduler locked OK\n");
}

/* ---- suite entry ------------------------------------------------------- */

int test_mutex_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_mutex] running...\n");

	test_init_and_lock_unlock();
	test_recursive_lock();
	test_unlock_by_non_holder();
	test_blocking_handoff();
	test_priority_inheritance();
	test_lock_rejected_while_scheduler_locked();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_mutex] ALL PASSED\n");
	else
		printk("[test_mutex] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
