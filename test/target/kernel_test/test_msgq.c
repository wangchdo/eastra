/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side message queue tests (part of test_kernel)
 *
 * Runs on the real board.  Invoked as part of the "test_kernel" shell
 * command.  Exercises eas_msgq with real threads:
 *
 *   - init / put / get, FIFO order
 *   - full-queue rejection with NO_WAIT
 *   - reset
 *   - blocking get woken by a producer thread
 *   - blocking put woken by a consumer thread
 *   - multiple messages handed off in order
 *   - timeout
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <errno.h>

#include <eas/clock.h>
#include <eas/msgq.h>
#include <eas/sched.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/kernel.h>
#include <sched.h>

#include "test_kernel.h"

EAS_TEST_DEFINE_COUNTER();

#define TEST_MSG_SIZE 4u
#define TEST_MAX_MSGS 4u

/* ---- non-blocking tests -------------------------------------------------- */

static void test_init_put_get(void)
{
	static struct eas_msgq mq;
	static uint32_t buf[TEST_MAX_MSGS];

	TEST_ASSERT_EQ(eas_msgq_init(&mq, TEST_MSG_SIZE, TEST_MAX_MSGS, buf), 0, "init failed");
	TEST_ASSERT_TRUE(eas_msgq_is_empty(&mq), "init not empty");

	uint32_t in = 0x11223344;
	TEST_ASSERT_EQ(eas_msgq_put(&mq, &in, EAS_MSGQ_NO_WAIT), 0, "put failed");
	TEST_ASSERT_EQ(eas_msgq_num_used_get(&mq), 1, "used != 1 after put");
	TEST_ASSERT_FALSE(eas_msgq_is_empty(&mq), "empty after put");

	uint32_t out = 0;
	TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), 0, "get failed");
	TEST_ASSERT_EQ(out, 0x11223344, "message corrupted");
	TEST_ASSERT_TRUE(eas_msgq_is_empty(&mq), "not empty after get");

	printk("  init/put/get OK\n");
}

static void test_fifo_order(void)
{
	static struct eas_msgq mq;
	static uint32_t buf[TEST_MAX_MSGS];

	eas_msgq_init(&mq, TEST_MSG_SIZE, TEST_MAX_MSGS, buf);

	for (uint32_t i = 0; i < TEST_MAX_MSGS; i++)
		TEST_ASSERT_EQ(eas_msgq_put(&mq, &i, EAS_MSGQ_NO_WAIT), 0, "put failed");

	TEST_ASSERT_TRUE(eas_msgq_is_full(&mq), "queue not full");

	/* Further put with NO_WAIT must fail. */
	uint32_t extra = 0xDEAD;
	TEST_ASSERT_EQ(eas_msgq_put(&mq, &extra, EAS_MSGQ_NO_WAIT), -ENOMEM,
		       "put on full succeeded");

	/* Drain and check FIFO order. */
	for (uint32_t i = 0; i < TEST_MAX_MSGS; i++) {
		uint32_t out = 0;
		TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), 0, "get failed");
		TEST_ASSERT_EQ(out, i, "FIFO order broken");
	}

	/* Further get with NO_WAIT must fail. */
	uint32_t out = 0;
	TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), -ENOMEM,
		       "get on empty succeeded");

	printk("  FIFO order OK\n");
}

static void test_wraparound(void)
{
	/* Small queue: fill, drain, refill to force head/tail wrap. */
	static struct eas_msgq mq;
	static uint32_t buf[TEST_MAX_MSGS];

	eas_msgq_init(&mq, TEST_MSG_SIZE, TEST_MAX_MSGS, buf);

	for (int round = 0; round < 3; round++) {
		for (uint32_t i = 0; i < TEST_MAX_MSGS; i++)
			TEST_ASSERT_EQ(eas_msgq_put(&mq, &i, EAS_MSGQ_NO_WAIT), 0, "put failed");
		for (uint32_t i = 0; i < TEST_MAX_MSGS; i++) {
			uint32_t out = 0;
			TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), 0, "get failed");
			TEST_ASSERT_EQ(out, i, "wraparound corrupted message");
		}
	}

	printk("  wraparound OK\n");
}

static void test_reset(void)
{
	static struct eas_msgq mq;
	static uint32_t buf[TEST_MAX_MSGS];

	eas_msgq_init(&mq, TEST_MSG_SIZE, TEST_MAX_MSGS, buf);

	uint32_t in = 1;
	eas_msgq_put(&mq, &in, EAS_MSGQ_NO_WAIT);
	eas_msgq_put(&mq, &in, EAS_MSGQ_NO_WAIT);

	eas_msgq_reset(&mq);
	TEST_ASSERT_TRUE(eas_msgq_is_empty(&mq), "not empty after reset");
	TEST_ASSERT_EQ(eas_msgq_num_used_get(&mq), 0, "used != 0 after reset");

	/* Queue must be usable after reset. */
	uint32_t out = 0;
	TEST_ASSERT_EQ(eas_msgq_put(&mq, &in, EAS_MSGQ_NO_WAIT), 0, "put after reset failed");
	TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), 0, "get after reset failed");
	TEST_ASSERT_EQ(out, 1, "message corrupted after reset");

	printk("  reset OK\n");
}

/* ---- blocking hand-off (consumer blocks) ---------------------------------- */

static struct eas_msgq handoff_mq;
static uint32_t handoff_buf[TEST_MAX_MSGS];
static struct eas_thread producer_thread;
static char producer_stack[2048];
/* Thread priorities for this file, relative to the shell thread
 * (EAS_THREAD_PRIO_SHELL): cases rely on the ordering only. */
#define PRIO_CONSUMER 20 /* above the shell: runs when it sleeps */
#define PRIO_PRODUCER 15 /* below CONSUMER, above the shell      */

static struct eas_thread consumer_thread;
static char consumer_stack[2048];
static volatile int consumer_got;
static volatile uint32_t consumer_val;

static void consumer_worker(void *arg)
{
	(void)arg;
	uint32_t val = 0;
	int ret = eas_msgq_get(&handoff_mq, &val, EAS_MSGQ_WAIT_FOREVER);
	consumer_val = val;
	consumer_got = (ret == 0) ? 1 : -1;
	for (;;)
		eas_thread_sleep(1000);
}

static void producer_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(20);
	uint32_t val = 0xCAFEBABE;
	eas_msgq_put(&handoff_mq, &val, EAS_MSGQ_NO_WAIT);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_blocking_get(void)
{
	consumer_got = 0;
	consumer_val = 0;
	eas_msgq_init(&handoff_mq, TEST_MSG_SIZE, TEST_MAX_MSGS, handoff_buf);

	eas_thread_create(&consumer_thread, "mq_c", PRIO_CONSUMER, consumer_stack,
			  sizeof(consumer_stack), consumer_worker, NULL);
	eas_thread_create(&producer_thread, "mq_p", PRIO_PRODUCER, producer_stack,
			  sizeof(producer_stack), producer_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(300);
	while (!consumer_got && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(consumer_got, 1, "blocked consumer not woken by producer");
	TEST_ASSERT_EQ(consumer_val, 0xCAFEBABE, "message corrupted across hand-off");

	ksched_remove_from_ready(&consumer_thread);
	ksched_remove_from_ready(&producer_thread);
	printk("  blocking get OK\n");
}

/* ---- blocking hand-off (producer blocks) ---------------------------------- */

static struct eas_msgq full_mq;
static uint32_t full_buf[TEST_MAX_MSGS];
static struct eas_thread blocked_producer_thread;
static char blocked_producer_stack[2048];
static struct eas_thread drainer_thread;
static char drainer_stack[2048];
static volatile int producer_done;

static void blocked_producer_worker(void *arg)
{
	(void)arg;
	/* Queue is pre-filled by the test: the first put blocks until the
	 * drainer consumes. */
	uint32_t val = 0x55AA55AA;
	int ret = eas_msgq_put(&full_mq, &val, EAS_MSGQ_WAIT_FOREVER);
	producer_done = (ret == 0) ? 1 : -1;
	for (;;)
		eas_thread_sleep(1000);
}

static void drainer_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(20);
	uint32_t val = 0;
	/* Drain everything so the blocked producer can proceed. */
	while (!eas_msgq_is_empty(&full_mq))
		eas_msgq_get(&full_mq, &val, EAS_MSGQ_NO_WAIT);
	for (;;)
		eas_thread_sleep(1000);
}

static void test_blocking_put(void)
{
	producer_done = 0;
	eas_msgq_init(&full_mq, TEST_MSG_SIZE, TEST_MAX_MSGS, full_buf);

	/* Pre-fill the queue so the producer must block. */
	uint32_t val = 0;
	for (uint32_t i = 0; i < TEST_MAX_MSGS; i++)
		eas_msgq_put(&full_mq, &val, EAS_MSGQ_NO_WAIT);
	TEST_ASSERT_TRUE(eas_msgq_is_full(&full_mq), "queue not full before blocking put");

	eas_thread_create(&blocked_producer_thread, "mq_bp", PRIO_CONSUMER, blocked_producer_stack,
			  sizeof(blocked_producer_stack), blocked_producer_worker, NULL);
	eas_thread_create(&drainer_thread, "mq_d", PRIO_PRODUCER, drainer_stack,
			  sizeof(drainer_stack), drainer_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(300);
	while (!producer_done && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(producer_done, 1, "blocked producer not woken by consumer");

	ksched_remove_from_ready(&blocked_producer_thread);
	ksched_remove_from_ready(&drainer_thread);
	printk("  blocking put OK\n");
}

/* ---- multiple messages in order ------------------------------------------ */

static struct eas_msgq multi_mq;
static uint32_t multi_buf[TEST_MAX_MSGS];
static struct eas_thread multi_sender_thread;
static char multi_sender_stack[2048];
static struct eas_thread multi_recv_thread;
static char multi_recv_stack[2048];
static volatile int multi_failures;
static volatile int multi_sent;
static volatile int multi_recv_done;

static void multi_sender_worker(void *arg)
{
	(void)arg;
	eas_thread_sleep(20);
	for (uint32_t i = 0; i < TEST_MAX_MSGS; i++)
		eas_msgq_put(&multi_mq, &i, EAS_MSGQ_WAIT_FOREVER);
	multi_sent = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void multi_recv_worker(void *arg)
{
	(void)arg;
	for (uint32_t i = 0; i < TEST_MAX_MSGS; i++) {
		uint32_t val = 0;
		int ret = eas_msgq_get(&multi_mq, &val, EAS_MSGQ_WAIT_FOREVER);
		if (ret != 0 || val != i)
			multi_failures++;
	}
	multi_recv_done = 1;
	for (;;)
		eas_thread_sleep(1000);
}

static void test_multi_message_handoff(void)
{
	multi_failures = 0;
	multi_sent = 0;
	multi_recv_done = 0;
	eas_msgq_init(&multi_mq, TEST_MSG_SIZE, TEST_MAX_MSGS, multi_buf);

	eas_thread_create(&multi_recv_thread, "mq_mr", PRIO_CONSUMER, multi_recv_stack,
			  sizeof(multi_recv_stack), multi_recv_worker, NULL);
	eas_thread_create(&multi_sender_thread, "mq_ms", PRIO_PRODUCER, multi_sender_stack,
			  sizeof(multi_sender_stack), multi_sender_worker, NULL);

	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(300);
	while (!(multi_sent && multi_recv_done) && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_TRUE(multi_sent, "sender did not finish");
	TEST_ASSERT_TRUE(multi_recv_done, "receiver did not finish");
	TEST_ASSERT_EQ(multi_failures, 0, "multi-message hand-off saw wrong data");

	ksched_remove_from_ready(&multi_sender_thread);
	ksched_remove_from_ready(&multi_recv_thread);
	printk("  multi-message hand-off OK\n");
}

/* ---- timeout ------------------------------------------------------------- */

static struct eas_msgq timeout_mq;
static uint32_t timeout_buf[TEST_MAX_MSGS];
static struct eas_thread timeout_thread;
static char timeout_stack[2048];
static volatile int timeout_ret;

static void timeout_worker(void *arg)
{
	(void)arg;
	uint32_t val = 0;
	timeout_ret = eas_msgq_get(&timeout_mq, &val, EAS_MS_TO_TICKS(50));
	for (;;)
		eas_thread_sleep(1000);
}

static void test_get_timeout(void)
{
	timeout_ret = 0;
	eas_msgq_init(&timeout_mq, TEST_MSG_SIZE, TEST_MAX_MSGS, timeout_buf);

	eas_thread_create(&timeout_thread, "mq_t", PRIO_CONSUMER, timeout_stack,
			  sizeof(timeout_stack), timeout_worker, NULL);

	/* Nobody sends; the consumer must time out. */
	eas_tick_t deadline = eas_tick_get() + EAS_MS_TO_TICKS(300);
	while (timeout_ret == 0 && (int32_t)(eas_tick_get() - deadline) < 0)
		eas_thread_sleep(10);

	TEST_ASSERT_EQ(timeout_ret, -ETIMEDOUT, "get did not time out");

	ksched_remove_from_ready(&timeout_thread);
	printk("  get timeout OK\n");
}

/* ---- scheduler-lock rejection --------------------------------------------- */

static void test_blocking_rejected_while_scheduler_locked(void)
{
	static struct eas_msgq mq;
	static uint32_t buf[TEST_MAX_MSGS];
	uint32_t in = 1;
	uint32_t out = 0;

	eas_msgq_init(&mq, TEST_MSG_SIZE, TEST_MAX_MSGS, buf);

	/* Empty queue: a blocking get is rejected. */
	eas_sched_lock();
	TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_WAIT_FOREVER), -EDEADLK,
		       "blocking get under sched lock not rejected");
	/* NO_WAIT keeps working under the lock (it never blocks). */
	TEST_ASSERT_NE(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), 0,
		       "NO_WAIT get on empty succeeded");
	eas_sched_unlock();
	TEST_ASSERT_TRUE(mlist_is_empty(&mq.recv_waiters), "recv waiter staged under sched lock");

	/* Full queue: a blocking put is rejected. */
	TEST_ASSERT_TRUE(eas_msgq_is_empty(&mq), "queue not empty after rejected get");
	for (uint32_t i = 0; i < TEST_MAX_MSGS; i++)
		TEST_ASSERT_EQ(eas_msgq_put(&mq, &in, EAS_MSGQ_NO_WAIT), 0, "fill put failed");
	TEST_ASSERT_TRUE(eas_msgq_is_full(&mq), "queue not full after fill");
	eas_sched_lock();
	TEST_ASSERT_EQ(eas_msgq_put(&mq, &in, EAS_MSGQ_WAIT_FOREVER), -EDEADLK,
		       "blocking put under sched lock not rejected");
	TEST_ASSERT_EQ(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT), 0, "NO_WAIT get failed");
	TEST_ASSERT_EQ(out, 1, "message corrupted");
	eas_sched_unlock();
	TEST_ASSERT_TRUE(mlist_is_empty(&mq.send_waiters), "send waiter staged under sched lock");

	printk("  blocking rejected while scheduler locked OK\n");
}

/* ---- suite entry -------------------------------------------------------- */

int test_msgq_run(void)
{
	EAS_TEST_RESET();
	printk("\n[test_msgq] running...\n");

	test_init_put_get();
	test_fifo_order();
	test_wraparound();
	test_reset();
	test_blocking_get();
	test_blocking_put();
	test_multi_message_handoff();
	test_get_timeout();
	test_blocking_rejected_while_scheduler_locked();

	if (EAS_TEST_FAILURES() == 0)
		printk("[test_msgq] ALL PASSED\n");
	else
		printk("[test_msgq] %d FAILURE(S)\n", EAS_TEST_FAILURES());

	return EAS_TEST_FAILURES();
}
