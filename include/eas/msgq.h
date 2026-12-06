/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Fixed-size message queue
 *
 * A kernel message queue that copies fixed-size messages into a circular
 * buffer.  Producers block when the queue is full; consumers block when
 * it is empty.  Both sides support timed waits and ISR-safe non-blocking
 * variants.
 *
 * The queue does not use semaphores internally -- wait queues are plain
 * mlist lists, and a @c used counter tracks the number of queued
 * messages, avoiding the redundant counters a two-semaphore design
 * would carry.
 *
 * Usage:
 *   static char buf[N_MSGS * MSG_SIZE];
 *   struct eas_msgq mq;
 *   eas_msgq_init(&mq, MSG_SIZE, N_MSGS, buf);
 *   eas_msgq_put(&mq, &data, EAS_MSGQ_WAIT_FOREVER);
 *   eas_msgq_get(&mq, &out, EAS_MSGQ_WAIT_FOREVER);
 */

#ifndef EAS_MSGQ_H
#define EAS_MSGQ_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <eas/clock.h>
#include <eas/mlist.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EAS_MSGQ_NO_WAIT      ((eas_tick_t)0)
#define EAS_MSGQ_WAIT_FOREVER ((eas_tick_t) - 1)

struct eas_msgq {
	uint8_t *buffer;
	size_t msg_size;
	uint32_t max_msgs;
	uint32_t head;
	uint32_t tail;
	uint32_t used;
	struct mlist send_waiters;
	struct mlist recv_waiters;
};

/**
 * @brief Initialize a message queue.
 *
 * @param mq       Queue descriptor (caller-provided).
 * @param msg_size Size of each message in bytes.
 * @param max_msgs Maximum number of messages the queue can hold.
 * @param buffer   Caller-provided storage of at least
 *                 @p msg_size * @p max_msgs bytes (must be suitably
 *                 aligned for the message type).
 * @return 0 on success, -EINVAL on bad arguments.
 */
int eas_msgq_init(struct eas_msgq *mq, size_t msg_size, uint32_t max_msgs, void *buffer);

/**
 * @brief Send a message, blocking if the queue is full.
 *
 * @param mq      Queue descriptor.
 * @param msg     Pointer to message data (copied into the queue).
 * @param timeout Ticks to wait (EAS_MSGQ_NO_WAIT / EAS_MSGQ_WAIT_FOREVER).
 * @return 0 on success, -EINVAL on bad args, -ETIMEDOUT on timeout.
 *         Returns -EINVAL if called from ISR with a non-zero timeout,
 *         -EDEADLK when a wait would be required while preemption is
 *         disabled (eas_sched_lock).
 */
int eas_msgq_put(struct eas_msgq *mq, const void *msg, eas_tick_t timeout);

/**
 * @brief Receive a message, blocking if the queue is empty.
 *
 * @param mq      Queue descriptor.
 * @param msg     Pointer to destination buffer (copied from the queue).
 * @param timeout Ticks to wait (EAS_MSGQ_NO_WAIT / EAS_MSGQ_WAIT_FOREVER).
 * @return 0 on success, -EINVAL on bad args, -ETIMEDOUT on timeout.
 *         Returns -EINVAL if called from ISR with a non-zero timeout,
 *         -EDEADLK when a wait would be required while preemption is
 *         disabled (eas_sched_lock).
 */
int eas_msgq_get(struct eas_msgq *mq, void *msg, eas_tick_t timeout);

/**
 * @brief Non-blocking send from ISR context.
 *
 * @param mq  Queue descriptor.
 * @param msg Pointer to message data.
 * @return 0 on success, -ENOMEM if the queue is full.
 */
int eas_msgq_put_from_isr(struct eas_msgq *mq, const void *msg);

/**
 * @brief Non-blocking receive from ISR context.
 *
 * @param mq  Queue descriptor.
 * @param msg Pointer to destination buffer.
 * @return 0 on success, -ENOMEM if the queue is empty.
 */
int eas_msgq_get_from_isr(struct eas_msgq *mq, void *msg);

/**
 * @brief Query the number of messages currently queued.
 *
 * @param mq Queue descriptor.
 * @return Message count.
 */
static inline uint32_t eas_msgq_num_used_get(const struct eas_msgq *mq)
{
	return mq->used;
}

/**
 * @brief Query the number of free slots.
 *
 * @param mq Queue descriptor.
 * @return Free slot count.
 */
static inline uint32_t eas_msgq_num_free_get(const struct eas_msgq *mq)
{
	return mq->max_msgs - mq->used;
}

/**
 * @brief Test whether the queue is empty.
 *
 * @param mq Queue descriptor.
 * @return true if empty.
 */
static inline bool eas_msgq_is_empty(const struct eas_msgq *mq)
{
	return mq->used == 0;
}

/**
 * @brief Test whether the queue is full.
 *
 * @param mq Queue descriptor.
 * @return true if full.
 */
static inline bool eas_msgq_is_full(const struct eas_msgq *mq)
{
	return mq->used >= mq->max_msgs;
}

/**
 * @brief Reset the queue to empty.
 *
 * Drops every buffered message and wakes all blocked producers and
 * consumers so the semantics with pending operations stay defined:
 * each woken operation re-evaluates against the emptied queue.
 * Producers find free space and complete their put on the next
 * retry; consumers find the queue still empty and re-block for the
 * remainder of their absolute deadline (or fail it if already
 * past).
 *
 * @param mq Queue descriptor.
 */
void eas_msgq_reset(struct eas_msgq *mq);

#ifdef __cplusplus
}
#endif

#endif /* EAS_MSGQ_H */
