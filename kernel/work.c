/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel workqueue: deferred callbacks in thread context
 *
 * One dedicated thread consumes a FIFO of struct eas_work.  The
 * semaphore counts queued works; eas_work_cancel() unlinks a
 * pending work without consuming its token, so the worker can
 * take a token and find the list empty (one harmless spurious
 * wake-up per cancel -- the token bookkeeping stays drainable
 * instead of drifting permanently).
 *
 * Everything the worker does follows the kernel ordering rule
 * (see sched.c): list surgery under the critical section, the
 * callback strictly outside it -- work callbacks run in plain
 * thread context and may block.
 */

#include <eas/config.h>
#include <eas/kernel.h>
#include <eas/mlist.h>
#include <eas/semaphore.h>
#include <eas/thread.h>
#include <eas/timer.h>
#include <eas/work.h>
#include <stdbool.h>
#include <stdint.h>

/* ---- State ---------------------------------------------------------------*/

static struct mlist g_work_pending;
static struct eas_sem g_work_sem;

static struct eas_thread g_work_tcb;
static char g_work_stack[CONFIG_WORKQUEUE_STACK_SIZE];

/* ---- Worker thread --------------------------------------------------------*/

static void work_thread_entry(void *arg)
{
	(void)arg;

	for (;;) {
		eas_sem_take(&g_work_sem, EAS_SEM_WAIT_FOREVER);

		unsigned int key = eas_enter_critical();
		struct mlist_node *node = mlist_peek_head(&g_work_pending);
		struct eas_work *w =
			(node != NULL) ? mlist_entry(node, struct eas_work, node) : NULL;
		if (w != NULL)
			mlist_remove(node);
		eas_exit_critical(key);

		/* Thread context, no lock held: the callback may use
		 * the blocking kernel APIs (at the cost of delaying
		 * every other queued work). */
		if (w != NULL)
			w->fn(w->arg);
	}
}

/* ---- Public API -----------------------------------------------------------*/

void eas_work_init(struct eas_work *work, void (*fn)(void *arg), void *arg)
{
	work->fn = fn;
	work->arg = arg;
	mlist_node_init(&work->node);
}

void eas_work_submit(struct eas_work *work)
{
	unsigned int key = eas_enter_critical();

	/* Coalesce: one queue entry per pending episode. */
	if (!mlist_node_in_list(&work->node)) {
		mlist_append(&g_work_pending, &work->node);
		eas_exit_critical(key);
		eas_sem_give(&g_work_sem);
		return;
	}

	eas_exit_critical(key);
}

bool eas_work_is_pending(const struct eas_work *work)
{
	return mlist_node_in_list(&work->node);
}

void eas_work_cancel(struct eas_work *work)
{
	unsigned int key = eas_enter_critical();

	/* The matching semaphore token stays behind: the worker
	 * drains it with one empty pass (see file comment). */
	if (mlist_node_in_list(&work->node))
		mlist_remove(&work->node);

	eas_exit_critical(key);
}

/* ---- Delayed work ---------------------------------------------------------*/

/** Timer expiry (ISR context): just submit the embedded work. */
static void dwork_expire(void *arg)
{
	struct eas_dwork *dwork = arg;

	eas_work_submit(&dwork->work);
}

void eas_dwork_init(struct eas_dwork *dwork, void (*fn)(void *arg), void *arg)
{
	eas_work_init(&dwork->work, fn, arg);
	eas_timer_init(&dwork->timer, dwork_expire, dwork);
}

void eas_dwork_schedule(struct eas_dwork *dwork, eas_tick_t delay)
{
	eas_timer_start(&dwork->timer, delay);
}

void eas_dwork_cancel(struct eas_dwork *dwork)
{
	eas_timer_stop(&dwork->timer);
	eas_work_cancel(&dwork->work);
}

/* ---- Init ------------------------------------------------------------------*/

void kwork_init(void)
{
	mlist_init(&g_work_pending);
	eas_sem_init(&g_work_sem, 0, UINT32_MAX);

	eas_thread_create(&g_work_tcb, "work", CONFIG_WORKQUEUE_THREAD_PRIORITY, g_work_stack,
			  sizeof(g_work_stack), work_thread_entry, NULL);
}
