/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side unit tests for the message queue API declared in
 * <eas/msgq.h>.  Follows the same testing pattern as test_sem.c:
 * the host arch stub switches threads synchronously, so blocking
 * paths are exercised by staging waiters manually.
 */

#include "test_host.h"

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <eas/clock.h>
#include "init.h"
#include <eas/msgq.h>
#include <eas/sched.h>
#include <eas/thread.h>

#include <sched.h>

static struct eas_thread threads[4];
static char stacks[4][4096];

static void worker(void *arg)
{
	(void)arg;
}

/* ---- tests -------------------------------------------------------------- */

static void test_init(void)
{
	static char buf[4 * sizeof(int)];
	struct eas_msgq mq;

	assert(eas_msgq_init(&mq, sizeof(int), 4, buf) == 0);
	assert(eas_msgq_is_empty(&mq));
	assert(!eas_msgq_is_full(&mq));
	assert(eas_msgq_num_used_get(&mq) == 0);
	assert(eas_msgq_num_free_get(&mq) == 4);

	puts("  init OK");
}

static void test_init_bad_args(void)
{
	static char buf[4];
	struct eas_msgq mq;

	assert(eas_msgq_init(NULL, sizeof(int), 4, buf) == -EINVAL);
	assert(eas_msgq_init(&mq, 0, 4, buf) == -EINVAL);
	assert(eas_msgq_init(&mq, sizeof(int), 0, buf) == -EINVAL);
	assert(eas_msgq_init(&mq, sizeof(int), 4, NULL) == -EINVAL);

	puts("  init bad args OK");
}

static void test_put_get_basic(void)
{
	static char buf[4 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 4, buf);

	int val = 42;
	assert(eas_msgq_put(&mq, &val, EAS_MSGQ_NO_WAIT) == 0);
	assert(eas_msgq_num_used_get(&mq) == 1);
	assert(!eas_msgq_is_empty(&mq));

	int out = 0;
	assert(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT) == 0);
	assert(out == 42);
	assert(eas_msgq_is_empty(&mq));

	puts("  put/get basic OK");
}

static void test_fill_drain(void)
{
	static char buf[3 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 3, buf);

	for (int i = 0; i < 3; i++)
		assert(eas_msgq_put(&mq, &i, EAS_MSGQ_NO_WAIT) == 0);

	assert(eas_msgq_is_full(&mq));
	assert(eas_msgq_num_free_get(&mq) == 0);

	/* Fourth put should fail. */
	int extra = 99;
	assert(eas_msgq_put(&mq, &extra, EAS_MSGQ_NO_WAIT) == -ENOMEM);

	/* Drain in order. */
	for (int i = 0; i < 3; i++) {
		int out = -1;
		assert(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT) == 0);
		assert(out == i);
	}

	assert(eas_msgq_is_empty(&mq));

	/* Get from empty should fail. */
	int dummy;
	assert(eas_msgq_get(&mq, &dummy, EAS_MSGQ_NO_WAIT) == -ENOMEM);

	puts("  fill/drain OK");
}

static void test_wraparound(void)
{
	static char buf[3 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 3, buf);

	/* Fill and drain twice to force head/tail past max_msgs. */
	for (int round = 0; round < 3; round++) {
		for (int i = 0; i < 3; i++) {
			int v = round * 10 + i;
			assert(eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT) == 0);
		}
		for (int i = 0; i < 3; i++) {
			int out = -1;
			assert(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT) == 0);
			assert(out == round * 10 + i);
		}
	}

	assert(mq.head == 0);
	assert(mq.tail == 0);
	assert(eas_msgq_is_empty(&mq));

	puts("  wraparound OK");
}

static void test_reset(void)
{
	static char buf[4 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 4, buf);

	int v = 1;
	eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT);
	eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT);
	assert(eas_msgq_num_used_get(&mq) == 2);

	eas_msgq_reset(&mq);
	assert(eas_msgq_is_empty(&mq));
	assert(eas_msgq_num_used_get(&mq) == 0);

	puts("  reset OK");
}

static void test_isr_put_get(void)
{
	static char buf[2 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 2, buf);

	eas_host_set_isr(true);

	int v = 7;
	assert(eas_msgq_put_from_isr(&mq, &v) == 0);
	assert(eas_msgq_num_used_get(&mq) == 1);

	int out = 0;
	assert(eas_msgq_get_from_isr(&mq, &out) == 0);
	assert(out == 7);

	/* Empty get_from_isr. */
	assert(eas_msgq_get_from_isr(&mq, &out) == -ENOMEM);

	/* Fill and overflow. */
	eas_msgq_put_from_isr(&mq, &v);
	eas_msgq_put_from_isr(&mq, &v);
	assert(eas_msgq_put_from_isr(&mq, &v) == -ENOMEM);
	assert(arch_irq_enabled());

	eas_host_set_isr(false);

	puts("  ISR put/get OK");
}

static void test_put_rejected_in_isr_with_timeout(void)
{
	static char buf[2 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 2, buf);

	eas_host_set_isr(true);
	int v = 1;
	assert(eas_msgq_put(&mq, &v, EAS_MS_TO_TICKS(10)) == -EINVAL);
	assert(eas_msgq_get(&mq, &v, EAS_MS_TO_TICKS(10)) == -EINVAL);
	/* NO_WAIT is fine from ISR. */
	assert(eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT) == 0);
	eas_host_set_isr(false);

	puts("  ISR rejected with timeout OK");
}

/* Stage a thread as a waiter on a wait list, like test_sem.c does. */
static void stage_waiter(struct eas_thread *t, struct mlist *waiters)
{
	mlist_remove(&t->state_node);
	mlist_append(waiters, &t->wait_node);
}

static void test_put_wakes_recv_waiter(void)
{
	static char buf[2 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 2, buf);

	/* Stage threads[0] as blocked on recv. */
	stage_waiter(&threads[0], &mq.recv_waiters);
	assert(!mlist_is_empty(&mq.recv_waiters));

	int v = 123;
	assert(eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT) == 0);

	/* The waiter should have been woken (moved back to ready). */
	assert(ksched_thread_is_ready(&threads[0]));
	assert(mlist_is_empty(&mq.recv_waiters));

	/* Every kernel API must return with the (simulated)
	 * critical section released -- see arch_stub.c.  The
	 * waiter-wake paths are where a leak would hide. */
	assert(arch_irq_enabled());

	puts("  put wakes recv waiter OK");
}

static void test_get_wakes_send_waiter(void)
{
	static char buf[1 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 1, buf);

	/* Fill the queue. */
	int v = 55;
	eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT);

	/* Stage threads[0] as blocked on send. */
	stage_waiter(&threads[0], &mq.send_waiters);
	assert(!mlist_is_empty(&mq.send_waiters));

	int out = 0;
	assert(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT) == 0);
	assert(out == 55);

	/* The send waiter should have been woken. */
	assert(ksched_thread_is_ready(&threads[0]));
	assert(mlist_is_empty(&mq.send_waiters));
	assert(arch_irq_enabled());

	puts("  get wakes send waiter OK");
}

static void test_reset_wakes_blocked_waiters(void)
{
	static char buf[2 * sizeof(int)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(int), 2, buf);

	/* Fill the queue, stage a blocked producer on the full side
	 * and a blocked consumer on the empty side. */
	int v = 1;
	eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT);
	eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT);
	stage_waiter(&threads[2], &mq.send_waiters);
	stage_waiter(&threads[3], &mq.recv_waiters);
	assert(!mlist_is_empty(&mq.send_waiters));
	assert(!mlist_is_empty(&mq.recv_waiters));

	eas_msgq_reset(&mq);

	/* Every waiter is woken to re-evaluate against the emptied
	 * queue: the producer finds space on its retry, the consumer
	 * still nothing (it re-blocks when it really runs). */
	assert(mlist_is_empty(&mq.send_waiters));
	assert(mlist_is_empty(&mq.recv_waiters));
	assert(ksched_thread_is_ready(&threads[2]));
	assert(ksched_thread_is_ready(&threads[3]));
	assert(eas_msgq_is_empty(&mq));
	assert(arch_irq_enabled());

	puts("  reset wakes blocked waiters OK");
}

static void test_blocking_rejected_while_scheduler_locked(void)
{
	static char buf[1 * sizeof(int)];
	struct eas_msgq mq;
	int v = 1;
	int out = 0;

	eas_msgq_init(&mq, sizeof(int), 1, buf);

	/* Empty queue: get would block. */
	eas_sched_lock();
	assert(eas_msgq_get(&mq, &out, EAS_MSGQ_WAIT_FOREVER) == -EDEADLK);
	eas_sched_unlock();
	assert(mlist_is_empty(&mq.recv_waiters));

	/* Full queue: put would block. */
	assert(eas_msgq_put(&mq, &v, EAS_MSGQ_NO_WAIT) == 0);
	eas_sched_lock();
	assert(eas_msgq_put(&mq, &v, EAS_MSGQ_WAIT_FOREVER) == -EDEADLK);
	/* NO_WAIT keeps working under the lock (it never blocks). */
	assert(eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT) == 0);
	assert(out == 1);
	eas_sched_unlock();
	assert(mlist_is_empty(&mq.send_waiters));

	puts("  blocking rejected while scheduler locked OK");
}

static void test_msg_size_greater_than_ptr(void)
{
	struct item {
		int a;
		int b;
	};
	static char buf[3 * sizeof(struct item)];
	struct eas_msgq mq;
	eas_msgq_init(&mq, sizeof(struct item), 3, buf);

	struct item in = {10, 20};
	eas_msgq_put(&mq, &in, EAS_MSGQ_NO_WAIT);

	struct item out = {0, 0};
	eas_msgq_get(&mq, &out, EAS_MSGQ_NO_WAIT);
	assert(out.a == 10);
	assert(out.b == 20);

	puts("  msg_size > sizeof(void*) OK");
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

	test_init();
	test_init_bad_args();
	test_put_get_basic();
	test_fill_drain();
	test_wraparound();
	test_reset();
	test_isr_put_get();
	test_put_rejected_in_isr_with_timeout();
	test_put_wakes_recv_waiter();
	test_get_wakes_send_waiter();
	test_reset_wakes_blocked_waiters();
	test_blocking_rejected_while_scheduler_locked();
	test_msg_size_greater_than_ptr();

	puts("\nAll msgq tests passed.");
	return 0;
}
