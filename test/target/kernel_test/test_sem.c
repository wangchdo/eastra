/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side semaphore tests (part of test_kernel)
 *
 * Runs on the real board.  Invoked as part of the "test_kernel" shell
 * command.
 *
 * Most of the non-blocking paths (init, take with count, give, limit)
 * work identically on host and target.  The ISR-rejection and
 * blocking/timeout paths are adapted for the live scheduler:
 *
 *   - ISR rejection is skipped (we cannot fake ISR context on target).
 *   - Blocking is tested with real producer/consumer threads.
 */

#include <eas/thread.h>
#include <eas/clock.h>
#include <eas/semaphore.h>
#include <eas/sys/printk.h>
#include <eas/sched.h>

#include <errno.h>
#include <stdint.h>
#include <string.h>

#include <eas/kernel.h>
#include <sched.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

/* ---- non-blocking tests (same as host) --------------------------------- */

static void test_init_sets_count_and_limit(void)
{
	struct eas_sem sem;

	TEST_ASSERT_EQ(eas_sem_init(&sem, 2, 5), 0, "init returned error");
	TEST_ASSERT_EQ(sem.count, 2, "init count wrong");
	TEST_ASSERT_EQ(sem.limit, 5, "init limit wrong");

	printk("  init OK\n");
}

static void test_take_with_available_count(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 3, 10);

	TEST_ASSERT_EQ(eas_sem_take(&sem, EAS_SEM_NO_WAIT), 0, "take 1 failed");
	TEST_ASSERT_EQ(sem.count, 2, "count after take 1");

	TEST_ASSERT_EQ(eas_sem_take(&sem, EAS_SEM_NO_WAIT), 0, "take 2 failed");
	TEST_ASSERT_EQ(sem.count, 1, "count after take 2");

	printk("  take with available count OK\n");
}

static void test_take_no_wait_when_empty(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	int ret = eas_sem_take(&sem, EAS_SEM_NO_WAIT);
	TEST_ASSERT_NE(ret, 0, "take NO_WAIT on empty succeeded");
	TEST_ASSERT_EQ(sem.count, 0, "count changed on failed take");

	printk("  take NO_WAIT when empty OK\n");
}

static void test_give_increments_count(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	TEST_ASSERT_EQ(eas_sem_give(&sem), 0, "give 1 failed");
	TEST_ASSERT_EQ(sem.count, 1, "count after give 1");

	TEST_ASSERT_EQ(eas_sem_give(&sem), 0, "give 2 failed");
	TEST_ASSERT_EQ(sem.count, 2, "count after give 2");

	printk("  give increments OK\n");
}

static void test_give_at_limit(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 5, 5);

	TEST_ASSERT_NE(eas_sem_give(&sem), 0, "give at limit succeeded");
	TEST_ASSERT_EQ(sem.count, 5, "count changed at limit");

	TEST_ASSERT_NE(eas_sem_give_all(&sem), 0, "give_all at limit succeeded");
	TEST_ASSERT_EQ(sem.count, 5, "count changed by give_all at limit");

	printk("  give at limit OK\n");
}

/* ---- blocking test with real threads ----------------------------------- */

/* Thread priorities for this file, relative to the shell thread
 * (EAS_THREAD_PRIO_SHELL): cases rely on the ordering only. */
#define PRIO_CONSUMER 5 /* consumer below producer: hand-off order */
#define PRIO_PRODUCER 6 /* just above the consumer              */

static struct eas_thread sem_consumer_thread;
static char sem_consumer_stack[2048];
static struct eas_thread sem_producer_thread;
static char sem_producer_stack[2048];

struct blocking_ctx {
	struct eas_sem sem;
	volatile int consumed;
	volatile int done;
	volatile int irq_released;
};

static void consumer_worker(void *arg)
{
	struct blocking_ctx *ctx = arg;

	eas_sem_take(&ctx->sem, EAS_SEM_WAIT_FOREVER);
	ctx->consumed = 1;

	for (;;)
		eas_thread_sleep(1000);
}

static void producer_worker(void *arg)
{
	struct blocking_ctx *ctx = arg;

	eas_thread_sleep(20);
	eas_sem_give(&ctx->sem);
	/* White-box: give must return with the kernel IRQ lock
	 * released.  A past bug returned from the waiter-wake path
	 * with the section still held; the leak self-heals at the
	 * next trap, so only this direct observation catches it. */
	ctx->irq_released = arch_kernel_irq_enabled();
	ctx->done = 1;

	for (;;)
		eas_thread_sleep(1000);
}

static void test_blocking_take_and_give(void)
{
	static struct blocking_ctx ctx;

	memset(&ctx, 0, sizeof(ctx));
	eas_sem_init(&ctx.sem, 0, 10);

	eas_thread_create(&sem_consumer_thread, "sem_c", PRIO_CONSUMER, sem_consumer_stack,
			  sizeof(sem_consumer_stack), consumer_worker, &ctx);
	eas_thread_create(&sem_producer_thread, "sem_p", PRIO_PRODUCER, sem_producer_stack,
			  sizeof(sem_producer_stack), producer_worker, &ctx);

	/* Wait up to 200ms for the producer to give and consumer to wake. */
	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (!ctx.consumed && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_TRUE(ctx.done, "producer did not run");
	TEST_ASSERT_TRUE(ctx.consumed, "consumer did not wake after give");
	TEST_ASSERT_TRUE(ctx.irq_released, "give returned with the kernel IRQ lock held");

	printk("  blocking take/give OK\n");

	ksched_remove_from_ready(&sem_consumer_thread);
	ksched_remove_from_ready(&sem_producer_thread);
}

/* ---- scheduler-lock rejection ------------------------------------------- */

static void test_take_rejected_while_scheduler_locked(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 10);

	eas_sched_lock();
	int ret = eas_sem_take(&sem, EAS_SEM_WAIT_FOREVER);
	eas_sched_unlock();

	/* Blocking with preemption disabled is rejected (no other
	 * thread could run to give); the caller stays runnable and the
	 * waiters list untouched. */
	TEST_ASSERT_EQ(ret, -EDEADLK, "blocking take under sched lock not rejected");
	TEST_ASSERT_TRUE(mlist_is_empty(&sem.waiters), "waiter staged under sched lock");
	TEST_ASSERT_EQ(sem.count, 0, "count changed by rejected take");

	/* NO_WAIT keeps working under the lock (it never blocks). */
	eas_sched_lock();
	ret = eas_sem_take(&sem, EAS_SEM_NO_WAIT);
	eas_sched_unlock();
	TEST_ASSERT_NE(ret, 0, "NO_WAIT take on empty succeeded");

	printk("  take rejected while scheduler locked OK\n");
}

/* ---- suite entry ------------------------------------------------------- */

int test_sem_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_sem] running...\n");

	test_init_sets_count_and_limit();
	test_take_with_available_count();
	test_take_no_wait_when_empty();
	test_give_increments_count();
	test_give_at_limit();
	test_blocking_take_and_give();
	test_take_rejected_while_scheduler_locked();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_sem] ALL PASSED\n");
	else
		printk("[test_sem] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
