/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for the thread stack guard (CONFIG_STACK_GUARD).
 *
 * kernel/thread.c paints the guard when a thread is created and
 * answers kthread_stack_overflowed(); the scheduler acts on that
 * answer.  What a real overflow leads to is eas_panic(), which ends
 * the process here, so this covers the detection only: what is
 * painted, what counts as overwritten, and which stacks are refused.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>

#include <eas/config.h>
#include <eas/thread.h>

#include "init.h"
#include <sched.h>

#include "test_host.h"

/* The pattern kernel/thread.c paints with; it is private to that
 * file, so the value is repeated here on purpose: a change there must
 * show up here. */
#define GUARD_BYTE 0xA5

static struct eas_thread g_tcb;
static char g_stack[512];

static void worker_entry(void *arg)
{
	(void)arg;
}

/* A thread on g_stack, taken off the ready queue: the guard is all
 * this file looks at, and nothing must pick the thread afterwards. */
static struct eas_thread *create_thread(size_t stack_size)
{
	struct eas_thread *t = eas_thread_create(&g_tcb, "guard", TEST_PRIO_LOW, g_stack,
						 stack_size, worker_entry, NULL);

	assert(t == &g_tcb);
	ksched_remove_from_ready(t);
	return t;
}

static void test_guard_is_painted_on_create(void)
{
	memset(g_stack, 0xEE, sizeof(g_stack));

	struct eas_thread *t = create_thread(sizeof(g_stack));

	/* The low end of the stack, and nothing else: the rest belongs to
	 * the thread from the first instruction on. */
	for (size_t i = 0; i < CONFIG_STACK_GUARD_SIZE; i++)
		assert((unsigned char)g_stack[i] == GUARD_BYTE);
	assert((unsigned char)g_stack[CONFIG_STACK_GUARD_SIZE] == 0xEE);
	assert(!kthread_stack_overflowed(t));

	printf("  guard painted at the low end on create OK\n");
}

static void test_every_guard_byte_counts(void)
{
	struct eas_thread *t = create_thread(sizeof(g_stack));

	/* One byte at a time, so no single compare can be skipped. */
	for (size_t i = 0; i < CONFIG_STACK_GUARD_SIZE; i++) {
		g_stack[i] ^= 0xFF;
		assert(kthread_stack_overflowed(t));
		g_stack[i] ^= 0xFF;
		assert(!kthread_stack_overflowed(t));
	}

	/* Above the guard is the thread's own stack, however hard it is
	 * used. */
	memset(g_stack + CONFIG_STACK_GUARD_SIZE, 0, sizeof(g_stack) - CONFIG_STACK_GUARD_SIZE);
	assert(!kthread_stack_overflowed(t));

	printf("  every guard byte counts, nothing above it does OK\n");
}

static void test_stack_that_cannot_hold_the_guard_is_refused(void)
{
	assert(CONFIG_STACK_GUARD_SIZE < sizeof(g_stack));

	assert(eas_thread_create(&g_tcb, "tiny", TEST_PRIO_LOW, g_stack, CONFIG_STACK_GUARD_SIZE,
				 worker_entry, NULL) == NULL);
	assert(eas_thread_create(&g_tcb, "tiny", TEST_PRIO_LOW, g_stack,
				 CONFIG_STACK_GUARD_SIZE - 1, worker_entry, NULL) == NULL);

	printf("  a stack no bigger than the guard is refused OK\n");
}

int main(void)
{
	eas_kernel_init();

	test_guard_is_painted_on_create();
	test_every_guard_byte_counts();
	test_stack_that_cannot_hold_the_guard_is_refused();

	printf("\nAll stack guard tests passed.\n");
	return 0;
}
