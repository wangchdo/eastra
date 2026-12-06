#include "test_host.h"
/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side unit tests for the event-group API declared in
 * <eas/event.h>.
 *
 * The host scheduler stub switches g_current_thread synchronously,
 * so blocking paths are driven by manually staging threads as
 * waiters (mirroring test_sem / test_mutex).  Tests cover:
 *
 *   - init state
 *   - set raises bits (OR) / clears bits (AND)
 *   - wait OR matches any bit
 *   - wait AND requires all bits
 *   - wait CLEAR consumes matched bits on success
 *   - wait current_event reports the full flag word
 *   - wait NO_WAIT when unsatisfied returns error
 *   - wait rejected from ISR context
 *   - wait rejected while preemption is disabled (-EDEADLK)
 *   - set wakes a staged waiter whose condition is now satisfied
 *   - set leaves a staged waiter whose condition is unmet blocked
 */

#include <assert.h>
#include <errno.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/event.h>
#include <eas/sched.h>
#include <eas/thread.h>

#include "init.h"
#include <sched.h>

static struct eas_thread threads[4];
static char stacks[4][4096];

static void worker(void *arg)
{
	(void)arg;
}

/* Stage a thread as if it had blocked on the event: pulled off the
 * ready queue and appended to the waiters list, with its wait
 * parameters recorded on the thread. */
static void stage_waiter(struct eas_thread *t, struct eas_event *e, uint32_t bits, uint8_t option)
{
	t->event_flags = bits;
	t->event_option = option;
	mlist_remove(&t->state_node);
	mlist_append(&e->waiters, &t->wait_node);
}

/* ---- tests -------------------------------------------------------------- */

static void test_init_state(void)
{
	struct eas_event e;
	assert(eas_event_init(&e) == 0);
	assert(e.event_flag == 0);
	assert(mlist_is_empty(&e.waiters));

	puts("  init OK");
}

static void test_set_or_raises_bits(void)
{
	struct eas_event e;
	eas_event_init(&e);

	assert(eas_event_set(&e, 0x1, EAS_EVENT_OR) == 0);
	assert(e.event_flag == 0x1);

	assert(eas_event_set(&e, 0x4, EAS_EVENT_OR) == 0);
	assert(e.event_flag == 0x5);

	/* OR-ing an already-set bit is a no-op. */
	assert(eas_event_set(&e, 0x1, EAS_EVENT_OR) == 0);
	assert(e.event_flag == 0x5);

	puts("  set OR raises bits OK");
}

static void test_set_and_clears_bits(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0x7;

	assert(eas_event_set(&e, 0x2, EAS_EVENT_AND) == 0);
	assert(e.event_flag == 0x5);

	puts("  set AND clears bits OK");
}

static void test_wait_or_matches_any(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0x2;

	/* OR: any of 0x1|0x2 set -> matches immediately. */
	assert(eas_event_wait(&e, 0x1 | 0x2, EAS_EVENT_OR, NULL, EAS_EVENT_NO_WAIT) == 0);

	/* OR with none set -> no match. */
	assert(eas_event_wait(&e, 0x4, EAS_EVENT_OR, NULL, EAS_EVENT_NO_WAIT) == -EINVAL);

	puts("  wait OR matches any OK");
}

static void test_wait_and_requires_all(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0x3;

	/* AND: all of 0x1|0x2 set -> matches. */
	assert(eas_event_wait(&e, 0x1 | 0x2, EAS_EVENT_AND, NULL, EAS_EVENT_NO_WAIT) == 0);

	/* AND with partial bits -> no match. */
	e.event_flag = 0x1;
	assert(eas_event_wait(&e, 0x1 | 0x2, EAS_EVENT_AND, NULL, EAS_EVENT_NO_WAIT) == -EINVAL);

	puts("  wait AND requires all OK");
}

static void test_wait_clear_consumes_bits(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0x3;

	/* OR|CLEAR: match any, then clear the matched bits. */
	assert(eas_event_wait(&e, 0x2, EAS_EVENT_OR | EAS_EVENT_CLEAR, NULL, EAS_EVENT_NO_WAIT) ==
	       0);
	assert(e.event_flag == 0x1);

	/* AND|CLEAR: match all, then clear them. */
	e.event_flag = 0x7;
	assert(eas_event_wait(&e, 0x1 | 0x4, EAS_EVENT_AND | EAS_EVENT_CLEAR, NULL,
			      EAS_EVENT_NO_WAIT) == 0);
	assert(e.event_flag == 0x2);

	puts("  wait CLEAR consumes bits OK");
}

static void test_wait_current_event_reports_flags(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0xAB;

	uint32_t cur = 0;
	assert(eas_event_wait(&e, 0x2, EAS_EVENT_OR, &cur, EAS_EVENT_NO_WAIT) == 0);
	assert(cur == 0xAB);

	puts("  wait current_event reports flags OK");
}

static void test_wait_no_wait_when_unsatisfied(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0;

	int ret = eas_event_wait(&e, 0x1, EAS_EVENT_OR, NULL, EAS_EVENT_NO_WAIT);
	assert(ret == -EINVAL);
	assert(e.event_flag == 0);
	assert(mlist_is_empty(&e.waiters));

	puts("  wait NO_WAIT when unsatisfied OK");
}

static void test_wait_rejected_in_isr(void)
{
	struct eas_event e;
	eas_event_init(&e);
	e.event_flag = 0x1;

	eas_host_set_isr(true);
	int ret = eas_event_wait(&e, 0x1, EAS_EVENT_OR, NULL, EAS_EVENT_WAIT_FOREVER);
	eas_host_set_isr(false);

	assert(ret == -EINVAL);
	assert(e.event_flag == 0x1);

	puts("  wait rejected in ISR OK");
}

static void test_set_wakes_satisfied_waiter(void)
{
	struct eas_event e;
	eas_event_init(&e);

	/* Stage a waiter wanting bit 0x2 (OR). */
	stage_waiter(&threads[1], &e, 0x2, EAS_EVENT_OR);
	assert(!ksched_thread_is_ready(&threads[1]));

	/* Setting an unrelated bit must not wake it. */
	eas_event_set(&e, 0x1, EAS_EVENT_OR);
	assert(!ksched_thread_is_ready(&threads[1]));

	/* Setting the wanted bit wakes the waiter. */
	eas_event_set(&e, 0x2, EAS_EVENT_OR);
	assert(ksched_thread_is_ready(&threads[1]));
	assert(mlist_is_empty(&e.waiters));

	/* Every kernel API must return with the (simulated)
	 * critical section released -- see arch_stub.c.  The
	 * waiter-wake paths are where a leak would hide. */
	assert(arch_irq_enabled());

	puts("  set wakes satisfied waiter OK");
}

static void test_set_skips_unsatisfied_waiter(void)
{
	struct eas_event e;
	eas_event_init(&e);

	/* Waiter wanting all of 0x1|0x2 (AND). */
	stage_waiter(&threads[1], &e, 0x1 | 0x2, EAS_EVENT_AND);

	/* Set only 0x1 -> still unsatisfied. */
	eas_event_set(&e, 0x1, EAS_EVENT_OR);
	assert(!ksched_thread_is_ready(&threads[1]));
	assert(!mlist_is_empty(&e.waiters));

	/* Set 0x2 -> now satisfied. */
	eas_event_set(&e, 0x2, EAS_EVENT_OR);
	assert(ksched_thread_is_ready(&threads[1]));
	assert(mlist_is_empty(&e.waiters));

	puts("  set skips unsatisfied waiter OK");
}

static void test_wait_rejected_while_scheduler_locked(void)
{
	struct eas_event e;

	eas_event_init(&e);

	eas_sched_lock();
	int ret = eas_event_wait(&e, 0x1, EAS_EVENT_OR, NULL, EAS_EVENT_WAIT_FOREVER);
	eas_sched_unlock();

	/* Blocking with preemption disabled is rejected outright (no
	 * other thread could run to set the bits, and the old wait
	 * path corrupted the scheduler lists). */
	assert(ret == -EDEADLK);
	assert(mlist_is_empty(&e.waiters));
	assert(e.event_flag == 0);

	/* NO_WAIT keeps working under the lock (it never blocks). */
	eas_sched_lock();
	ret = eas_event_wait(&e, 0x1, EAS_EVENT_OR, NULL, EAS_EVENT_NO_WAIT);
	eas_sched_unlock();
	assert(ret == -EINVAL);

	puts("  wait rejected while scheduler locked OK");
}

static void test_set_wakes_multiple_waiters(void)
{
	struct eas_event e;
	eas_event_init(&e);

	/* Two waiters wanting different bits (OR). */
	stage_waiter(&threads[1], &e, 0x1, EAS_EVENT_OR);
	stage_waiter(&threads[2], &e, 0x4, EAS_EVENT_OR);

	/* Setting both bits at once wakes both. */
	eas_event_set(&e, 0x5, EAS_EVENT_OR);
	assert(ksched_thread_is_ready(&threads[1]));
	assert(ksched_thread_is_ready(&threads[2]));
	assert(mlist_is_empty(&e.waiters));
	assert(arch_irq_enabled());

	puts("  set wakes multiple waiters OK");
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
	test_set_or_raises_bits();
	test_set_and_clears_bits();
	test_wait_or_matches_any();
	test_wait_and_requires_all();
	test_wait_clear_consumes_bits();
	test_wait_current_event_reports_flags();
	test_wait_no_wait_when_unsatisfied();
	test_wait_rejected_in_isr();
	test_set_wakes_satisfied_waiter();
	test_set_skips_unsatisfied_waiter();
	test_wait_rejected_while_scheduler_locked();
	test_set_wakes_multiple_waiters();

	puts("All event tests passed.");
	return 0;
}
