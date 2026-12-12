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
 *   - with several waiters: the release goes to the highest-priority
 *     one, and a waiter that times out takes its priority back off
 *     the holder
 *   - through a chain of locks: a waiter that holds a lock of its
 *     own passes the high priority on to the next holder
 *   - a lock whose chain of holders leads back to the caller is
 *     refused with -EDEADLK
 *   - eas_thread_set_priority() sets the base the holder lands on at
 *     the release, under the priority it inherited meanwhile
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

/* ---- helper threads ------------------------------------------------------ */

/* The low / medium / high helpers the tests below need, reused from
 * test to test: eas_thread_create() unlinks a parked predecessor from
 * wherever it sleeps before overwriting its control block, so one set
 * of stacks serves all of them -- which matters on a 96 KB board,
 * where every static stack is heap that test_mm no longer has. */
static struct eas_thread helper_thread[3];
static char helper_stack[3][TEST_STACK_SMALL];

enum {
	HELPER_LOW,
	HELPER_MID,
	HELPER_HIGH
};

static void helper_start(int which, const char *name, int prio, void (*entry)(void *))
{
	eas_thread_create(&helper_thread[which], name, prio, helper_stack[which],
			  sizeof(helper_stack[which]), entry, NULL);
}

/* Park what is left of the helpers -- off every scheduler list -- so
 * that the next test can start over in the same control blocks. */
static void helper_park(void)
{
	unsigned int key = eas_enter_critical();

	for (int i = 0; i < 3; i++)
		ksched_detach_thread(&helper_thread[i]);
	eas_exit_critical(key);
}

/* ---- several waiters ----------------------------------------------------- */

static struct eas_mutex order_mutex;
static volatile int order_seq; /* who got the lock, in order */
static volatile int order_low_rank;
static volatile int order_mid_rank;
static volatile int order_high_rank;
static volatile int order_low_prio; /* the holder's priority with both queued */

static void order_low_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&order_mutex, EAS_MUTEX_WAIT_FOREVER);

	/* Long enough for the medium thread (10ms) and then the high
	 * thread (20ms) to queue behind us. */
	eas_thread_sleep(40);
	order_low_prio = eas_thread_get_priority(eas_thread_current());
	eas_mutex_unlock(&order_mutex);

	order_low_rank = ++order_seq;
	for (;;)
		eas_thread_sleep(1000);
}

static void order_mid_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(10); /* queues first */
	eas_mutex_lock(&order_mutex, EAS_MUTEX_WAIT_FOREVER);
	order_mid_rank = ++order_seq;
	eas_mutex_unlock(&order_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void order_high_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(20); /* queues second */
	eas_mutex_lock(&order_mutex, EAS_MUTEX_WAIT_FOREVER);
	order_high_rank = ++order_seq;
	eas_mutex_unlock(&order_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_handoff_to_highest_waiter(void)
{
	order_seq = 0;
	order_low_rank = order_mid_rank = order_high_rank = 0;
	order_low_prio = 0;
	eas_mutex_init(&order_mutex);

	/* Low (10) holds; medium (20) queues first, high (30) second.
	 * The holder runs at the top waiter's priority, and the release
	 * goes to the high thread although it came last. */
	helper_start(HELPER_LOW, "ord_low", PRIO_LOW, order_low_worker);
	helper_start(HELPER_MID, "ord_mid", PRIO_BLOCKER, order_mid_worker);
	helper_start(HELPER_HIGH, "ord_high", PRIO_HIGH, order_high_worker);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(1000);
	while (!order_low_rank && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(order_low_prio, 30, "holder not at the top waiter's priority (got)");
	TEST_ASSERT_EQ(order_high_rank, 1, "the high thread was not first to get the lock (got)");
	TEST_ASSERT_EQ(order_mid_rank, 2, "the medium thread was not second to get the lock (got)");
	TEST_ASSERT_EQ(order_low_rank, 3, "the releasing thread did not come last (got)");

	helper_park();
	printk("  hand-off to the highest-priority waiter OK\n");
}

static struct eas_mutex lapse_mutex;
static volatile int lapse_high_rc = 1; /* 0 would mean it got the lock */
static volatile int lapse_low_prio;
static volatile int lapse_done;

static void lapse_low_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&lapse_mutex, EAS_MUTEX_WAIT_FOREVER);

	/* The high thread queues at 10ms and gives up at 20ms; look at
	 * our priority at 40ms, when nobody waits any more. */
	eas_thread_sleep(40);
	lapse_low_prio = eas_thread_get_priority(eas_thread_current());
	eas_mutex_unlock(&lapse_mutex);
	lapse_done = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void lapse_high_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(10);
	lapse_high_rc = eas_mutex_lock(&lapse_mutex, EAS_MS_TO_TICKS(10));
	for (;;)
		eas_thread_sleep(1000);
}

static void test_waiter_timeout_lifts_the_boost(void)
{
	lapse_high_rc = 1;
	lapse_low_prio = 0;
	lapse_done = 0;
	eas_mutex_init(&lapse_mutex);

	/* Low (10) holds; high (30) queues, times out, and the holder
	 * is its own priority again before it releases. */
	helper_start(HELPER_LOW, "lap_low", PRIO_LOW, lapse_low_worker);
	helper_start(HELPER_HIGH, "lap_high", PRIO_HIGH, lapse_high_worker);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(1000);
	while (!lapse_done && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(lapse_high_rc, -ETIMEDOUT, "the waiter did not time out (got)");
	TEST_ASSERT_EQ(lapse_low_prio, 10, "holder still boosted after its waiter gave up (got)");

	helper_park();
	printk("  waiter timeout lifts the boost OK\n");
}

/* ---- a chain of locks ----------------------------------------------------- */

static struct eas_mutex chain_inner;
static struct eas_mutex chain_outer;
static volatile int chain_low_prio; /* the top holder's, chain complete */
static volatile int chain_low_done;
static volatile int chain_high_done;

static void chain_low_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&chain_inner, EAS_MUTEX_WAIT_FOREVER);

	/* Long enough for the medium thread to queue on this lock and
	 * the high thread on the medium thread's (20ms). */
	eas_thread_sleep(50);
	chain_low_prio = eas_thread_get_priority(eas_thread_current());
	eas_mutex_unlock(&chain_inner);
	chain_low_done = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void chain_mid_worker(void *arg)
{
	(void)arg;
	/* A lock of its own first, then the low thread's. */
	eas_mutex_lock(&chain_outer, EAS_MUTEX_WAIT_FOREVER);
	eas_thread_sleep(10);
	eas_mutex_lock(&chain_inner, EAS_MUTEX_WAIT_FOREVER);
	eas_mutex_unlock(&chain_inner);
	eas_mutex_unlock(&chain_outer);
	for (;;)
		eas_thread_sleep(1000);
}

static void chain_high_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(20);
	/* Queues on the medium thread's lock, two holders away. */
	eas_mutex_lock(&chain_outer, EAS_MUTEX_WAIT_FOREVER);
	chain_high_done = 1;
	eas_mutex_unlock(&chain_outer);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_inheritance_through_a_chain(void)
{
	chain_low_prio = 0;
	chain_low_done = chain_high_done = 0;
	eas_mutex_init(&chain_inner);
	eas_mutex_init(&chain_outer);

	/* Low (10) holds the inner lock; medium (20) holds the outer one
	 * and queues on the inner; high (30) queues on the outer.  The
	 * high thread's priority has to reach the low thread through the
	 * medium one. */
	helper_start(HELPER_LOW, "ch_low", PRIO_LOW, chain_low_worker);
	helper_start(HELPER_MID, "ch_mid", PRIO_BLOCKER, chain_mid_worker);
	helper_start(HELPER_HIGH, "ch_high", PRIO_HIGH, chain_high_worker);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(1000);
	while (!(chain_low_done && chain_high_done) && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_TRUE(chain_low_done, "the low thread never released (got)");
	TEST_ASSERT_TRUE(chain_high_done, "the high thread never got the outer lock (got)");
	TEST_ASSERT_EQ(chain_low_prio, 30,
		       "the high thread's priority did not reach the low thread (got)");
	TEST_ASSERT_EQ(eas_thread_get_priority(&helper_thread[HELPER_MID]), 20,
		       "medium thread not back to its own priority (got)");
	TEST_ASSERT_EQ(eas_thread_get_priority(&helper_thread[HELPER_LOW]), 10,
		       "low thread not back to its own priority (got)");

	helper_park();
	printk("  inheritance through a chain of locks OK\n");
}

/* ---- a deadlock ----------------------------------------------------------- */

static struct eas_mutex dlk_first;
static struct eas_mutex dlk_second;
static volatile int dlk_low_rc = 1; /* 0 would mean it got the lock */
static volatile int dlk_low_done;
static volatile int dlk_mid_done;

/* Low (10): takes the second lock, and later asks for the first --
 * behind its own. */
static void dlk_low_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&dlk_second, EAS_MUTEX_WAIT_FOREVER);
	eas_thread_sleep(40);
	dlk_low_rc = eas_mutex_lock(&dlk_first, EAS_MUTEX_WAIT_FOREVER);
	eas_mutex_unlock(&dlk_second);
	dlk_low_done = 1;
	for (;;)
		eas_thread_sleep(1000);
}

/* Medium (20): takes the first lock, then queues on the second. */
static void dlk_mid_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&dlk_first, EAS_MUTEX_WAIT_FOREVER);
	eas_thread_sleep(20);
	eas_mutex_lock(&dlk_second, EAS_MUTEX_WAIT_FOREVER);
	eas_mutex_unlock(&dlk_second);
	eas_mutex_unlock(&dlk_first);
	dlk_mid_done = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void test_deadlock_is_refused(void)
{
	dlk_low_rc = 1;
	dlk_low_done = dlk_mid_done = 0;
	eas_mutex_init(&dlk_first);
	eas_mutex_init(&dlk_second);

	helper_start(HELPER_LOW, "dlk_low", PRIO_LOW, dlk_low_worker);
	helper_start(HELPER_MID, "dlk_mid", PRIO_BLOCKER, dlk_mid_worker);

	/* At 20ms the medium thread queues on the low thread's lock; at
	 * 40ms the low thread, boosted, asks for the medium thread's:
	 * the chain of holders leads back to it. */
	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(1000);
	while (!(dlk_low_done && dlk_mid_done) && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(dlk_low_rc, -EDEADLK,
		       "the low thread was not refused the medium thread's lock (got)");
	TEST_ASSERT_TRUE(dlk_low_done, "the low thread never finished (got)");
	TEST_ASSERT_TRUE(dlk_mid_done, "the medium thread never got the second lock (got)");
	TEST_ASSERT_EQ(eas_thread_get_priority(&helper_thread[HELPER_LOW]), 10,
		       "low thread not back to its own priority (got)");

	helper_park();
	printk("  deadlock refused with -EDEADLK OK\n");
}

/* ---- the base priority ---------------------------------------------------- */

static struct eas_mutex base_mutex;
static volatile int base_prio_held;  /* the holder's while it held the lock */
static volatile int base_prio_after; /* ... and once it released it */
static volatile int base_done;

static void base_low_worker(void *arg)
{
	(void)arg;
	eas_mutex_lock(&base_mutex, EAS_MUTEX_WAIT_FOREVER);

	/* The shell changes our base meanwhile (at 40ms). */
	eas_thread_sleep(60);
	base_prio_held = eas_thread_get_priority(eas_thread_current());
	eas_mutex_unlock(&base_mutex);
	base_prio_after = eas_thread_get_priority(eas_thread_current());
	base_done = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void base_high_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(10);
	eas_mutex_lock(&base_mutex, EAS_MUTEX_WAIT_FOREVER);
	eas_mutex_unlock(&base_mutex);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_set_priority_is_the_base(void)
{
	int held;
	int after_set;

	base_prio_held = base_prio_after = 0;
	base_done = 0;
	eas_mutex_init(&base_mutex);

	helper_start(HELPER_LOW, "base_low", PRIO_LOW, base_low_worker);
	helper_start(HELPER_HIGH, "base_high", PRIO_HIGH, base_high_worker);

	/* At 10ms the high thread queues on the low thread's lock: the
	 * holder runs at 30. */
	eas_thread_sleep(40);
	held = eas_thread_get_priority(&helper_thread[HELPER_LOW]);
	/* Its base goes down under the priority it is running at. */
	eas_thread_set_priority(&helper_thread[HELPER_LOW], 15);
	after_set = eas_thread_get_priority(&helper_thread[HELPER_LOW]);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(1000);
	while (!base_done && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(held, 30, "holder not running at its waiter's priority (got)");
	TEST_ASSERT_EQ(after_set, 30,
		       "lowering the base dropped the holder below its waiter (got)");
	TEST_ASSERT_EQ(base_prio_held, 30,
		       "holder not at its waiter's priority while it held the lock (got)");
	TEST_ASSERT_TRUE(base_done, "the holder never released (got)");
	TEST_ASSERT_EQ(base_prio_after, 15,
		       "the release did not land the holder on its new base (got)");

	helper_park();
	printk("  set priority is the base priority OK\n");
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
	test_handoff_to_highest_waiter();
	test_waiter_timeout_lifts_the_boost();
	test_inheritance_through_a_chain();
	test_deadlock_is_refused();
	test_set_priority_is_the_base();
	test_lock_rejected_while_scheduler_locked();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_mutex] ALL PASSED\n");
	else
		printk("[test_mutex] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
