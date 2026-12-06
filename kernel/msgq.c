/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Message queue implementation
 *
 * Fixed-size circular buffer with two wait queues (send_waiters for
 * producers blocked on a full queue, recv_waiters for consumers
 * blocked on an empty queue).  No semaphores are used -- a @c used
 * counter tracks the message count and blocking/waking is done
 * directly via mlist + ksched_wakeup, matching the pattern in sem.c
 * and event.c.
 */

#include <errno.h>
#include <stdbool.h>
#include <string.h>

#include <eas/arch.h>
#include <eas/clock.h>
#include <eas/mlist.h>
#include <eas/msgq.h>
#include <eas/thread.h>

#include <sched.h>

static void msgq_copy_in(struct eas_msgq *mq, const void *msg)
{
	memcpy(&mq->buffer[mq->head * mq->msg_size], msg, mq->msg_size);
	if (++mq->head >= mq->max_msgs)
		mq->head = 0;
	mq->used++;
}

static void msgq_copy_out(struct eas_msgq *mq, void *msg)
{
	memcpy(msg, &mq->buffer[mq->tail * mq->msg_size], mq->msg_size);
	if (++mq->tail >= mq->max_msgs)
		mq->tail = 0;
	mq->used--;
}

static bool msgq_wake_one(struct mlist *waiters)
{
	struct mlist_node *node = mlist_peek_head(waiters);
	if (node != NULL) {
		struct eas_thread *t = mlist_entry(node, struct eas_thread, wait_node);
		return ksched_wakeup(t);
	}
	return false;
}

int eas_msgq_init(struct eas_msgq *mq, size_t msg_size, uint32_t max_msgs, void *buffer)
{
	if (mq == NULL || msg_size == 0 || max_msgs == 0 || buffer == NULL)
		return -EINVAL;

	mq->buffer = buffer;
	mq->msg_size = msg_size;
	mq->max_msgs = max_msgs;
	mq->head = 0;
	mq->tail = 0;
	mq->used = 0;
	mlist_init(&mq->send_waiters);
	mlist_init(&mq->recv_waiters);

	return 0;
}

void eas_msgq_reset(struct eas_msgq *mq)
{
	if (mq == NULL)
		return;

	bool switch_required = false;
	unsigned int key = eas_enter_critical();

	mq->head = 0;
	mq->tail = 0;
	mq->used = 0;

	/* Define the semantics for blocked operations: every waiter is
	 * woken to re-evaluate against the emptied queue.  Producers
	 * find space and complete their put on the next loop pass;
	 * consumers find it still empty and re-block for the remainder
	 * of their absolute deadline (or fail it if already past). */
	struct mlist_node *pos;
	struct mlist_node *tmp;

	mlist_for_each_safe(&mq->send_waiters, pos, tmp) {
		struct eas_thread *t = mlist_entry(pos, struct eas_thread, wait_node);
		if (ksched_wakeup(t))
			switch_required = true;
	}
	mlist_for_each_safe(&mq->recv_waiters, pos, tmp) {
		struct eas_thread *t = mlist_entry(pos, struct eas_thread, wait_node);
		if (ksched_wakeup(t))
			switch_required = true;
	}

	eas_exit_critical(key);

	if (switch_required)
		eas_sched_yield();
}

int eas_msgq_put(struct eas_msgq *mq, const void *msg, eas_tick_t timeout)
{
	if (mq == NULL || msg == NULL)
		return -EINVAL;

	if (arch_in_isr() && timeout != EAS_MSGQ_NO_WAIT)
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;
	bool wakeup = false;
	/* Absolute deadline for the whole call (see eas_mutex_lock: a
	 * shrinking relative timeout double-counts wake-ups that lose
	 * the race and times out early). */
	eas_tick_t deadline = eas_tick_get() + timeout;

	for (;;) {
		unsigned int key = eas_enter_critical();

		if (!eas_msgq_is_full(mq)) {
			msgq_copy_in(mq, msg);
			bool switch_required = msgq_wake_one(&mq->recv_waiters);
			eas_exit_critical(key);
			if (switch_required)
				eas_sched_yield();
			return 0;
		}

		if (EAS_MSGQ_NO_WAIT == timeout) {
			eas_exit_critical(key);
			return -ENOMEM;
		}

		/* A wait under a preemption lock cannot make progress
		 * and would corrupt the scheduler lists when the yield
		 * fails to switch. */
		if (eas_sched_locked()) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		if (wakeup && EAS_MSGQ_WAIT_FOREVER != timeout &&
		    CLOCK_EXPIRED(deadline, eas_tick_get())) {
			eas_exit_critical(key);
			return -ETIMEDOUT;
		}

		ksched_remove_from_ready(cur);
		mlist_append(&mq->send_waiters, &cur->wait_node);
		if (EAS_MSGQ_WAIT_FOREVER != timeout)
			ksched_add_to_delay(cur, deadline - eas_tick_get());
		/* Registered: release before switching away (see sched.c). */
		eas_exit_critical(key);
		eas_sched_yield();
		wakeup = true;
	}
}

int eas_msgq_get(struct eas_msgq *mq, void *msg, eas_tick_t timeout)
{
	if (mq == NULL || msg == NULL)
		return -EINVAL;

	if (arch_in_isr() && timeout != EAS_MSGQ_NO_WAIT)
		return -EINVAL;

	struct eas_thread *cur = g_current_thread;
	bool wakeup = false;
	/* Absolute deadline for the whole call (see eas_mutex_lock: a
	 * shrinking relative timeout double-counts wake-ups that lose
	 * the race and times out early). */
	eas_tick_t deadline = eas_tick_get() + timeout;

	for (;;) {
		unsigned int key = eas_enter_critical();

		if (!eas_msgq_is_empty(mq)) {
			msgq_copy_out(mq, msg);
			bool switch_required = msgq_wake_one(&mq->send_waiters);
			eas_exit_critical(key);
			if (switch_required)
				eas_sched_yield();
			return 0;
		}

		if (EAS_MSGQ_NO_WAIT == timeout) {
			eas_exit_critical(key);
			return -ENOMEM;
		}

		/* See eas_msgq_put(): a wait under a preemption lock
		 * would deadlock and corrupt the scheduler lists. */
		if (eas_sched_locked()) {
			eas_exit_critical(key);
			return -EDEADLK;
		}

		if (wakeup && EAS_MSGQ_WAIT_FOREVER != timeout &&
		    CLOCK_EXPIRED(deadline, eas_tick_get())) {
			eas_exit_critical(key);
			return -ETIMEDOUT;
		}

		ksched_remove_from_ready(cur);
		mlist_append(&mq->recv_waiters, &cur->wait_node);
		if (EAS_MSGQ_WAIT_FOREVER != timeout)
			ksched_add_to_delay(cur, deadline - eas_tick_get());
		/* Registered: release before switching away (see sched.c). */
		eas_exit_critical(key);
		eas_sched_yield();
		wakeup = true;
	}
}

int eas_msgq_put_from_isr(struct eas_msgq *mq, const void *msg)
{
	if (mq == NULL || msg == NULL)
		return -EINVAL;

	unsigned int key = eas_enter_critical();

	if (eas_msgq_is_full(mq)) {
		eas_exit_critical(key);
		return -ENOMEM;
	}

	msgq_copy_in(mq, msg);
	bool switch_required = msgq_wake_one(&mq->recv_waiters);

	eas_exit_critical(key);

	if (switch_required)
		eas_sched_yield();

	return 0;
}

int eas_msgq_get_from_isr(struct eas_msgq *mq, void *msg)
{
	if (mq == NULL || msg == NULL)
		return -EINVAL;

	unsigned int key = eas_enter_critical();

	if (eas_msgq_is_empty(mq)) {
		eas_exit_critical(key);
		return -ENOMEM;
	}

	msgq_copy_out(mq, msg);
	bool switch_required = msgq_wake_one(&mq->send_waiters);

	eas_exit_critical(key);

	if (switch_required)
		eas_sched_yield();

	return 0;
}
