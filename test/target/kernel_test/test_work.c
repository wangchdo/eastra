/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side workqueue tests (part of test_kernel)
 *
 * Exercises the workqueue (kernel/work.c) against the live
 * scheduler: work runs in thread context (not ISR), queued works
 * execute FIFO, a blocking callback delays (but does not lose)
 * the works behind it, double submits coalesce, queued works can
 * be cancelled, and delayed work fires after its delay.
 *
 * The shell thread (EAS_THREAD_PRIO_SHELL, 10) sits below the
 * workqueue thread (CONFIG_WORKQUEUE_THREAD_PRIORITY, 15), so
 * submitted work preempts the busy-wait loops used here to
 * observe completion.
 */

#include <eas/arch.h>
#include <eas/clock.h>
#include <eas/sched.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <eas/work.h>

#include <stdbool.h>
#include <stdint.h>

#include <eas/kernel.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

/* Wait up to @p ms for @p cond to become true. */
static bool wait_until(volatile bool *cond, uint32_t ms)
{
	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(ms);

	while (!*cond && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	return *cond;
}

/* ---- work runs in thread context ----------------------------------------- */

static volatile bool ctx_ran;
static volatile int ctx_in_isr;

static void ctx_cb(void *arg)
{
	(void)arg;
	ctx_in_isr = arch_in_isr();
	ctx_ran = true;
}

static void test_submit_runs_in_thread_context(void)
{
	static struct eas_work w;

	ctx_ran = false;
	ctx_in_isr = -1;
	eas_work_init(&w, ctx_cb, NULL);

	eas_work_submit(&w);
	TEST_ASSERT_TRUE(wait_until(&ctx_ran, 200), "work never ran");
	TEST_ASSERT_EQ(ctx_in_isr, 0, "work callback ran in ISR context");

	printk("  submit runs in thread context OK\n");
}

/* ---- FIFO order + a blocking callback delays followers ------------------- */

static volatile int seq_step;
static volatile bool follower_ok;

static void blocking_first_cb(void *arg)
{
	(void)arg;
	eas_thread_sleep(EAS_MS_TO_TICKS(30)); /* may block: thread context */
	seq_step = 1;
}

static void follower_cb(void *arg)
{
	(void)arg;
	follower_ok = (seq_step == 1);
	seq_step = 2;
}

static void test_fifo_and_blocking_callback(void)
{
	static struct eas_work first;
	static struct eas_work second;

	seq_step = 0;
	follower_ok = false;
	eas_work_init(&first, blocking_first_cb, NULL);
	eas_work_init(&second, follower_cb, NULL);

	eas_work_submit(&first);
	eas_work_submit(&second);

	/* Both complete, in order, despite the first blocking. */
	TEST_ASSERT_TRUE(wait_until(&follower_ok, 500), "follower work never ran");
	TEST_ASSERT_EQ(seq_step, 2, "works ran out of order");
	TEST_ASSERT_TRUE(follower_ok, "follower ran before the blocker finished");

	printk("  FIFO order with blocking callback OK\n");
}

/* ---- double submit coalesces ---------------------------------------------- */

static volatile int coalesce_count;

static void coalesce_cb(void *arg)
{
	(void)arg;
	coalesce_count++;
}

static void test_double_submit_coalesces(void)
{
	static struct eas_work w;

	coalesce_count = 0;
	eas_work_init(&w, coalesce_cb, NULL);

	/* Under the preemption lock the workqueue cannot run yet, so
	 * the second submit must coalesce onto the still-pending
	 * first. */
	eas_sched_lock();
	eas_work_submit(&w);
	eas_work_submit(&w);
	TEST_ASSERT_TRUE(eas_work_is_pending(&w), "work not pending after submit");
	eas_sched_unlock();

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(200);
	while (coalesce_count == 0 && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);
	TEST_ASSERT_EQ(coalesce_count, 1, "coalescing failed (ran more than once)");

	printk("  double submit coalesces OK\n");
}

/* ---- cancel of a queued work ----------------------------------------------- */

static volatile int cancel_count;

static void cancel_cb(void *arg)
{
	(void)arg;
	cancel_count++;
}

static void test_cancel_queued_work(void)
{
	static struct eas_work w;

	cancel_count = 0;
	eas_work_init(&w, cancel_cb, NULL);

	eas_sched_lock();
	eas_work_submit(&w);
	TEST_ASSERT_TRUE(eas_work_is_pending(&w), "work not pending after submit");
	eas_work_cancel(&w);
	TEST_ASSERT_TRUE(!eas_work_is_pending(&w), "cancelled work still pending");
	eas_sched_unlock();

	/* The leftover semaphore token may spin the worker once
	 * (empty pass); the callback itself must never run. */
	eas_thread_sleep(EAS_MS_TO_TICKS(100));
	TEST_ASSERT_EQ(cancel_count, 0, "cancelled work ran");

	printk("  cancel queued work OK\n");
}

/* ---- delayed work ----------------------------------------------------------- */

static volatile bool dwork_ran;
static volatile eas_tick_t dwork_fired_at;

static void dwork_cb(void *arg)
{
	(void)arg;
	dwork_fired_at = eas_tick_get();
	dwork_ran = true;
}

static void test_dwork_fires_after_delay(void)
{
	static struct eas_dwork dw;

	dwork_ran = false;
	eas_dwork_init(&dw, dwork_cb, NULL);

	eas_tick_t start = eas_tick_get();
	eas_dwork_schedule(&dw, EAS_MS_TO_TICKS(50));

	TEST_ASSERT_TRUE(wait_until(&dwork_ran, 500), "delayed work never ran");
	int32_t elapsed = (int32_t)(dwork_fired_at - start);
	TEST_ASSERT_TRUE(elapsed >= (int32_t)EAS_MS_TO_TICKS(50), "delayed work fired early");

	printk("  dwork fires after delay OK (elapsed=%d ticks)\n", (int)elapsed);
}

/* ---- suite entry ----------------------------------------------------------- */

int test_work_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_work] running...\n");

	test_submit_runs_in_thread_context();
	test_fifo_and_blocking_callback();
	test_double_submit_coalesces();
	test_cancel_queued_work();
	test_dwork_fires_after_delay();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_work] ALL PASSED\n");
	else
		printk("[test_work] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
