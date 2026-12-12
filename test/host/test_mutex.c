#include "test_host.h"
/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side unit tests for the mutex API declared in <eas/mutex.h>.
 *
 * The host scheduler stub switches g_current_thread synchronously,
 * so blocking paths are awkward to drive from a single call site.
 * Instead we stage threads as waiters manually (mirroring test_sem)
 * and focus on the paths that complete in one pass:
 *
 *   - init state
 *   - lock when free
 *   - recursive lock by the holder
 *   - unlock decrements count, releases at zero
 *   - unlock by non-holder rejected
 *   - lock NO_WAIT when held by another returns error
 *   - lock rejected from ISR context
 *   - lock rejected while preemption is disabled (-EDEADLK)
 *   - lock rejected while there is no current thread (before the
 *     scheduler starts)
 *   - unlock rejected from ISR context
 *   - priority inheritance: holder's priority raised when a higher-
 *     priority thread blocks
 *   - priority disinheritance: holder's priority restored on release
 *   - unlock wakes one staged waiter
 *   - with several waiters: a release hands the lock over to the
 *     highest-priority one, which owns it before it runs, and a
 *     waiter that times out takes its priority back off the holder
 *   - through a chain of locks: a waiter that holds a lock passes
 *     the priority on, on blocking and on giving up, and a cycle
 *     (a deadlock) stops the walk
 *   - a lock that would close a cycle is refused with -EDEADLK
 *   - eas_thread_set_priority() sets the base the thread lands on at
 *     a release, and its change reaches the holder of the lock the
 *     thread queues on
 */

#include <assert.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/mutex.h>
#include <eas/sched.h>
#include <eas/thread.h>
#include <errno.h>

#include "init.h"
#include <clock.h>
#include <mutex.h>
#include <sched.h>

static struct eas_thread threads[4];
static char stacks[4][4096];

static void worker(void *arg)
{
	(void)arg;
}

/* ---- tests -------------------------------------------------------------- */

static void test_init_state(void)
{
	struct eas_mutex m;

	assert(eas_mutex_init(&m) == 0);
	assert(m.holder == NULL);
	assert(m.lock_count == 0);
	assert(mlist_is_empty(&m.waiters));
	assert(!mlist_node_in_list(&m.list_node));

	puts("  init OK");
}

static void test_lock_when_free(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 1);
	assert(m.holder == g_current_thread);
	assert(mlist_node_in_list(&m.list_node));

	eas_mutex_unlock(&m);
	assert(m.lock_count == 0);
	assert(m.holder == NULL);
	assert(!mlist_node_in_list(&m.list_node));

	puts("  lock/unlock when free OK");
}

static void test_recursive_lock(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 1);

	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 2);

	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	assert(m.lock_count == 3);

	eas_mutex_unlock(&m);
	assert(m.lock_count == 2);
	assert(m.holder == g_current_thread);

	eas_mutex_unlock(&m);
	assert(m.lock_count == 1);

	eas_mutex_unlock(&m);
	assert(m.lock_count == 0);
	assert(m.holder == NULL);

	puts("  recursive lock OK");
}

static void test_unlock_by_non_holder_rejected(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	/* threads[0] holds it. */
	m.holder = &threads[0];
	m.lock_count = 1;
	mlist_prepend(&threads[0].mutex_list, &m.list_node);

	/* Current thread is not the holder. */
	assert(eas_mutex_unlock(&m) == -EINVAL);
	assert(m.lock_count == 1);
	assert(m.holder == &threads[0]);

	/* Clean up so we don't corrupt other tests. */
	mlist_remove(&m.list_node);
	m.holder = NULL;
	m.lock_count = 0;

	puts("  unlock by non-holder rejected OK");
}

static void test_lock_no_wait_when_held_by_another(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);
	m.holder = &threads[0];
	m.lock_count = 1;

	int ret = eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT);
	assert(ret == -EINVAL);
	assert(m.lock_count == 1);
	assert(mlist_is_empty(&m.waiters));

	m.holder = NULL;
	m.lock_count = 0;

	puts("  lock NO_WAIT when held by another OK");
}

static void test_lock_rejected_in_isr(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	eas_host_set_isr(true);
	int ret = eas_mutex_lock(&m, EAS_MUTEX_WAIT_FOREVER);
	eas_host_set_isr(false);

	assert(ret == -EINVAL);
	assert(m.lock_count == 0);
	assert(m.holder == NULL);

	puts("  lock rejected in ISR OK");
}

/* Stage a thread as if it had blocked on the mutex: pulled off the
 * ready queue and appended to the waiters list. */
static void stage_waiter(struct eas_thread *t, struct eas_mutex *m)
{
	mlist_remove(&t->state_node);
	mlist_append(&m->waiters, &t->wait_node);
}

static void test_unlock_wakes_one_waiter(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	/* Current thread holds the mutex. */
	m.holder = g_current_thread;
	m.lock_count = 1;
	mlist_prepend(&g_current_thread->mutex_list, &m.list_node);

	/* Stage two waiters. */
	stage_waiter(&threads[1], &m);
	stage_waiter(&threads[2], &m);
	assert(mlist_length(&m.waiters) == 2);

	assert(eas_mutex_unlock(&m) == 0);

	/* One waiter woken -- and the lock is its own from the release
	 * on; the other stays queued. */
	assert(m.lock_count == 1);
	assert(m.holder == &threads[1]);
	assert(ksched_thread_is_ready(&threads[1]));
	assert(!ksched_thread_is_ready(&threads[2]));
	assert(mlist_length(&m.waiters) == 1);

	/* Every kernel API must return with the (simulated)
	 * critical section released -- see arch_stub.c.  The
	 * waiter-wake paths are where a leak would hide. */
	assert(arch_irq_enabled());

	/* Clean up the remaining staged waiter, then let the new holder
	 * give the lock up. */
	mlist_remove(&threads[2].wait_node);
	ksched_add_to_ready(&threads[2]);
	assert(eas_mutex_unlock(&m) == 0);
	assert(m.holder == NULL);

	puts("  unlock wakes one waiter OK");
}

/* ---- several waiters ---------------------------------------------------- *
 *
 * A release hands the lock over to one waiter; the others stay
 * queued, on the new holder.  The blocking branch of eas_mutex_lock()
 * needs the context switch the host stub cannot perform from one
 * call site, so block_on() stops just short of it: kmutex_enqueue()
 * is everything that branch does before it yields. */

static void block_on(struct eas_thread *t, struct eas_mutex *m)
{
	unsigned int key = eas_enter_critical();

	kmutex_enqueue(m, t);
	eas_exit_critical(key);
}

/* The clock interrupt: advance the tick and let it wake whoever is due. */
static void tick(eas_tick_t ticks)
{
	eas_host_set_isr(true);
	kclock_tick_inc(ticks);
	ksched_tick();
	eas_host_set_isr(false);
	g_switch_target = NULL;
}

/*
 * A waiter that gives up -- here its timeout runs out in the tick --
 * takes its priority back off the holder: nobody waits any more, so
 * the holder is nobody's proxy.
 */
static void test_waiter_timeout_lifts_the_boost(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);

	/* threads[0] is low (10) and holds the mutex. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	block_on(&threads[1], &m); /* high (30), for 10 ticks */
	ksched_add_to_delay(&threads[1], 10);
	assert(threads[0].sched_priority == 30);

	tick(11);

	assert(!mlist_node_in_list(&threads[1].wait_node));
	assert(ksched_thread_is_ready(&threads[1]));
	assert(threads[0].sched_priority == 10);

	assert(eas_mutex_unlock(&m) == 0);
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  waiter timeout lifts the boost OK");
}

/*
 * A release hands the lock over to the highest-priority waiter, not
 * to the oldest one: with a medium thread queued ahead of a high
 * thread, the high thread is the one that gets it.
 */
static void test_unlock_wakes_highest_waiter(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);

	/* threads[0] is low (10) and holds the mutex. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	block_on(&threads[2], &m); /* medium (20): queued first */
	block_on(&threads[1], &m); /* high (30): queued second */
	assert(threads[0].sched_priority == 30);

	assert(eas_mutex_unlock(&m) == 0);

	/* The high thread is woken -- and owns the lock from the release
	 * on, the medium thread still queued behind it. */
	assert(ksched_thread_is_ready(&threads[1]));
	assert(m.holder == &threads[1]);
	assert(m.lock_count == 1);
	assert(mlist_node_in(&m.list_node, &threads[1].mutex_list));
	assert(!ksched_thread_is_ready(&threads[2]));
	assert(mlist_length(&m.waiters) == 1);
	assert(threads[0].sched_priority == 10);
	assert(g_current_thread == &threads[1]);

	/* It gives the lock up in turn: the medium thread is next, and
	 * after that the lock is free with nobody queued. */
	assert(eas_mutex_unlock(&m) == 0);
	assert(m.holder == &threads[2]);
	assert(threads[1].sched_priority == 30);
	assert(ksched_thread_is_ready(&threads[2]));

	g_current_thread = &threads[2];
	assert(eas_mutex_unlock(&m) == 0);
	assert(m.holder == NULL);
	assert(m.lock_count == 0);
	assert(mlist_is_empty(&m.waiters));
	assert(threads[2].sched_priority == 20);
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  unlock wakes the highest-priority waiter OK");
}

/*
 * Before the scheduler starts there is no thread to own a lock.
 */
static void test_lock_rejected_without_current_thread(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;
	int ret;

	eas_mutex_init(&m);

	g_current_thread = NULL;
	ret = eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT);
	g_current_thread = saved;

	assert(ret == -EINVAL);
	assert(m.holder == NULL);

	puts("  lock rejected without a current thread OK");
}

static void test_unlock_rejected_in_isr(void)
{
	struct eas_mutex m;
	int ret;

	eas_mutex_init(&m);
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	eas_host_set_isr(true);
	ret = eas_mutex_unlock(&m);
	eas_host_set_isr(false);

	assert(ret == -EINVAL);
	assert(m.lock_count == 1); /* still held by its owner */
	assert(eas_mutex_unlock(&m) == 0);

	puts("  unlock rejected in ISR OK");
}

/* ---- a chain of locks --------------------------------------------------- *
 *
 * A waiter may hold a lock of its own: its priority has to travel
 * through it to whoever holds the lock it is waiting for.  Three
 * locks: threads[0] (low, 10) holds the inner one, threads[3] (5)
 * holds the middle one and queues on the inner, threads[2] (medium,
 * 20) holds the outer one and queues on the middle. */

static struct eas_mutex chain_inner;
static struct eas_mutex chain_middle;
static struct eas_mutex chain_outer;

static void chain_stage(void)
{
	eas_mutex_init(&chain_inner);
	eas_mutex_init(&chain_middle);
	eas_mutex_init(&chain_outer);

	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&chain_inner, EAS_MUTEX_NO_WAIT) == 0);
	g_current_thread = &threads[3];
	assert(eas_mutex_lock(&chain_middle, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[3], &chain_inner);
	g_current_thread = &threads[2];
	assert(eas_mutex_lock(&chain_outer, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[2], &chain_middle);
}

/* Tear a staged chain down without the hand-offs: every queued thread
 * back on the ready queue, every lock forgotten, every priority back
 * to base. */
static void chain_teardown(void)
{
	struct eas_mutex *locks[] = {&chain_inner, &chain_middle, &chain_outer};

	for (size_t i = 0; i < sizeof(locks) / sizeof(locks[0]); i++) {
		mlist_remove(&locks[i]->list_node);
		eas_mutex_init(locks[i]);
	}
	for (size_t i = 0; i < 4; i++) {
		struct eas_thread *t = &threads[i];

		if (mlist_node_in_list(&t->wait_node))
			mlist_remove(&t->wait_node);
		t->waiting_on = NULL;
		if (!mlist_node_in_list(&t->state_node))
			ksched_add_to_ready(t);
		eas_thread_set_priority(t, t->init_priority);
	}
}

/*
 * The high thread (30) queues on the outer lock: its priority reaches
 * the medium thread directly -- and, through it, the two below.
 */
static void test_inheritance_travels_the_chain(void)
{
	struct eas_thread *saved = g_current_thread;

	chain_stage();
	block_on(&threads[1], &chain_outer);

	assert(threads[2].sched_priority == 30);
	assert(threads[3].sched_priority == 30);
	assert(threads[0].sched_priority == 30);

	chain_teardown();
	g_current_thread = saved;

	puts("  inheritance travels the chain OK");
}

/*
 * Each release drops only its holder, to what the locks it still
 * holds call for, and hands the next lock on.
 */
static void test_release_unwinds_the_chain(void)
{
	struct eas_thread *saved = g_current_thread;

	chain_stage();
	block_on(&threads[1], &chain_outer);

	g_current_thread = &threads[0];
	assert(eas_mutex_unlock(&chain_inner) == 0);
	assert(threads[0].sched_priority == 10);
	/* The extra thread owns the inner lock from the release on, and
	 * still answers to the medium thread queued on its middle one. */
	assert(chain_inner.holder == &threads[3]);
	assert(threads[3].sched_priority == 30);
	assert(g_current_thread == &threads[3]);

	assert(eas_mutex_unlock(&chain_middle) == 0);
	assert(threads[3].sched_priority == 5);
	assert(chain_middle.holder == &threads[2]);
	assert(threads[2].sched_priority == 30);
	assert(g_current_thread == &threads[2]);

	assert(eas_mutex_unlock(&chain_outer) == 0);
	assert(threads[2].sched_priority == 20);
	assert(chain_outer.holder == &threads[1]);
	assert(g_current_thread == &threads[1]);
	assert(eas_mutex_unlock(&chain_outer) == 0);
	assert(chain_outer.holder == NULL);

	g_current_thread = &threads[2];
	assert(eas_mutex_unlock(&chain_middle) == 0);
	g_current_thread = &threads[3];
	assert(eas_mutex_unlock(&chain_inner) == 0);
	assert(threads[3].sched_priority == 5);
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  release unwinds the chain OK");
}

/*
 * When the high thread gives up instead -- its timeout runs out --
 * the drop travels as far as the boost did: every holder is itself
 * again, down to the one the high thread never queued on.
 */
static void test_timeout_unwinds_the_chain(void)
{
	struct eas_thread *saved = g_current_thread;

	chain_stage();
	block_on(&threads[1], &chain_outer);
	ksched_add_to_delay(&threads[1], 10);
	assert(threads[0].sched_priority == 30);

	tick(11);

	assert(!mlist_node_in_list(&threads[1].wait_node));
	assert(ksched_thread_is_ready(&threads[1]));
	assert(threads[2].sched_priority == 20);
	assert(threads[3].sched_priority == 20);
	assert(threads[0].sched_priority == 20); /* the medium thread still queues on it */

	chain_teardown();
	g_current_thread = saved;

	puts("  timeout unwinds the chain OK");
}

/*
 * A chain that closes into a cycle is a deadlock: inheritance cannot
 * open it, but neither walk may chase its tail.
 */
static void test_deadlock_cycle_terminates(void)
{
	struct eas_mutex a, b;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&a);
	eas_mutex_init(&b);

	/* threads[0] (10) holds a, threads[2] (20) holds b, and each
	 * queues on the other's lock. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&a, EAS_MUTEX_NO_WAIT) == 0);
	g_current_thread = &threads[2];
	assert(eas_mutex_lock(&b, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[0], &b);
	block_on(&threads[2], &a);
	assert(threads[0].sched_priority == 20);

	/* A high waiter on either lock reaches both -- and leaves again. */
	block_on(&threads[1], &a);
	assert(threads[0].sched_priority == 30);
	assert(threads[2].sched_priority == 30);
	ksched_add_to_delay(&threads[1], 10);
	tick(11);

	assert(!mlist_node_in_list(&threads[1].wait_node));
	assert(ksched_thread_is_ready(&threads[1]));
	assert(arch_irq_enabled());

	/* Dissolve it: the medium thread off a's queue by hand, then
	 * the locks in turn. */
	mlist_remove(&threads[2].wait_node);
	threads[2].waiting_on = NULL;
	ksched_add_to_ready(&threads[2]);
	g_current_thread = &threads[2];
	assert(eas_mutex_unlock(&b) == 0);
	assert(threads[2].sched_priority == 20);
	/* b goes to the low thread, queued on it. */
	assert(b.holder == &threads[0]);
	assert(ksched_thread_is_ready(&threads[0]));

	g_current_thread = &threads[0];
	assert(eas_mutex_unlock(&a) == 0);
	assert(threads[0].sched_priority == 10);
	assert(eas_mutex_unlock(&b) == 0);
	assert(arch_irq_enabled());
	g_current_thread = saved;

	puts("  deadlock cycle terminates OK");
}

static void test_lock_rejected_while_scheduler_locked(void)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	/* Held by another thread so a wait would be required. */
	m.holder = &threads[0];
	m.lock_count = 1;

	eas_sched_lock();
	int ret = eas_mutex_lock(&m, EAS_MUTEX_WAIT_FOREVER);
	eas_sched_unlock();

	/* Blocking with preemption disabled is rejected outright (the
	 * holder cannot run to release, and the old wait path
	 * corrupted the scheduler lists). */
	assert(ret == -EDEADLK);
	assert(mlist_is_empty(&m.waiters));
	assert(m.holder == &threads[0]);
	assert(m.lock_count == 1);
	assert(arch_irq_enabled());

	/* Recursive lock by the staged holder itself still works
	 * under the lock (completes without blocking). */
	m.holder = g_current_thread;
	eas_sched_lock();
	ret = eas_mutex_lock(&m, EAS_MUTEX_WAIT_FOREVER);
	eas_sched_unlock();
	assert(ret == 0);
	assert(m.lock_count == 2);

	puts("  lock rejected while scheduler locked OK");
}

/*
 * Priority inheritance: when a higher-priority thread blocks on a
 * mutex held by a lower-priority thread, the holder is boosted, and
 * at the release it is itself again.
 */
static void test_priority_inheritance(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);

	/* threads[0] is low priority (10) and holds the mutex. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);

	/* threads[1] (30) queues behind it: the holder runs at 30, on a
	 * base that is still 10. */
	block_on(&threads[1], &m);
	assert(threads[0].sched_priority == 30);
	assert(threads[0].init_priority == 10);

	/* On release the holder is itself again, and the lock is the
	 * waiter's from then on; it gives it up in turn. */
	assert(eas_mutex_unlock(&m) == 0);
	assert(threads[0].sched_priority == 10);
	assert(m.holder == &threads[1]);
	assert(g_current_thread == &threads[1]);
	assert(eas_mutex_unlock(&m) == 0);
	assert(m.holder == NULL);

	g_current_thread = saved;

	puts("  priority inheritance/disinheritance OK");
}

/*
 * A lock whose chain of holders leads back to the caller is a
 * deadlock: nobody up the chain can run to release.  It is refused
 * on the spot -- timed or not -- and the caller never leaves the
 * ready queue.
 */
static void test_deadlock_is_refused(void)
{
	struct eas_mutex a, b;
	struct eas_thread *saved = g_current_thread;
	int ret;

	eas_mutex_init(&a);
	eas_mutex_init(&b);

	/* threads[0] (10) holds a, threads[2] (20) holds b, and
	 * threads[0] queues on b. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&a, EAS_MUTEX_NO_WAIT) == 0);
	g_current_thread = &threads[2];
	assert(eas_mutex_lock(&b, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[0], &b);

	/* threads[2] asks for a: behind its holder, which waits on b --
	 * threads[2]'s own lock. */
	ret = eas_mutex_lock(&a, EAS_MUTEX_WAIT_FOREVER);
	assert(ret == -EDEADLK);
	ret = eas_mutex_lock(&a, 100);
	assert(ret == -EDEADLK);

	assert(mlist_is_empty(&a.waiters));
	assert(!mlist_node_in_list(&threads[2].wait_node));
	assert(threads[2].waiting_on == NULL);
	assert(ksched_thread_is_ready(&threads[2]));
	assert(a.holder == &threads[0]);
	assert(arch_irq_enabled());

	/* Open it the other way: threads[2] gives up b, which goes to
	 * threads[0], queued on it; threads[0] gives up both. */
	assert(eas_mutex_unlock(&b) == 0);
	assert(b.holder == &threads[0]);
	assert(threads[0].sched_priority == 10);
	g_current_thread = &threads[0];
	assert(eas_mutex_unlock(&b) == 0);
	assert(eas_mutex_unlock(&a) == 0);
	g_current_thread = saved;

	puts("  deadlock refused OK");
}

/*
 * The walk that looks for the deadlock ends everywhere else too: in
 * a cycle the caller is no part of -- a deadlock already in place up
 * the chain, which is not this caller's doing -- and it does not
 * mistake one for the caller's own.
 */
static void test_deadlock_walk_terminates(void)
{
	struct eas_mutex a, b, c;
	struct eas_mutex *locks[] = {&a, &b, &c};
	static const int base[] = {TEST_PRIO_LOW, TEST_PRIO_HIGH, TEST_PRIO_MEDIUM,
				   TEST_PRIO_EXTRA};

	eas_mutex_init(&a);
	eas_mutex_init(&b);
	eas_mutex_init(&c);

	/* threads[0] (10) holds a, threads[2] (20) holds b, and each
	 * queues on the other's: a deadlock between the two. */
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&a, EAS_MUTEX_NO_WAIT) == 0);
	g_current_thread = &threads[2];
	assert(eas_mutex_lock(&b, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[0], &b);
	block_on(&threads[2], &a);

	/* threads[3] (5) holds c and queues on a: behind the pair. */
	g_current_thread = &threads[3];
	assert(eas_mutex_lock(&c, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[3], &a);

	/* Each of the two is refused the other's lock. */
	assert(kmutex_would_deadlock(&a, &threads[2]));
	assert(kmutex_would_deadlock(&b, &threads[0]));

	/* Nobody else is: not the one queued behind the deadlock, nor a
	 * newcomer on either side of the cycle or on the lock held
	 * behind it. */
	assert(!kmutex_would_deadlock(&b, &threads[3]));
	assert(!kmutex_would_deadlock(&a, &threads[1]));
	assert(!kmutex_would_deadlock(&b, &threads[1]));
	assert(!kmutex_would_deadlock(&c, &threads[1]));

	/* Dissolve it by hand. */
	for (size_t i = 0; i < sizeof(locks) / sizeof(locks[0]); i++) {
		mlist_remove(&locks[i]->list_node);
		eas_mutex_init(locks[i]);
	}
	for (size_t i = 0; i < 4; i++) {
		struct eas_thread *t = &threads[i];

		if (mlist_node_in_list(&t->wait_node))
			mlist_remove(&t->wait_node);
		t->waiting_on = NULL;
		if (!mlist_node_in_list(&t->state_node))
			ksched_add_to_ready(t);
		eas_thread_set_priority(t, base[i]);
	}

	puts("  deadlock walk terminates OK");
}

/*
 * eas_thread_set_priority() sets the base: what the thread runs at
 * once nobody waits on it.  While a higher-priority thread does, the
 * thread keeps the inherited priority, and it does not lose the
 * change at the release.
 */
static void test_set_priority_is_the_base(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[1], &m); /* high (30) */
	assert(threads[0].sched_priority == 30);

	/* Lower than the boost, then higher than the base but still
	 * below it: the thread is held to its waiter either way. */
	eas_thread_set_priority(&threads[0], 5);
	assert(threads[0].sched_priority == 30);
	eas_thread_set_priority(&threads[0], 25);
	assert(threads[0].sched_priority == 30);
	assert(threads[0].init_priority == 25);

	/* And that is where the release lands it; the lock is the
	 * waiter's from then on. */
	assert(eas_mutex_unlock(&m) == 0);
	assert(threads[0].sched_priority == 25);
	assert(m.holder == &threads[1]);
	assert(g_current_thread == &threads[1]);
	assert(eas_mutex_unlock(&m) == 0);

	eas_thread_set_priority(&threads[0], 10); /* back for the later tests */
	assert(threads[0].sched_priority == 10);
	g_current_thread = saved;

	puts("  set priority is the base priority OK");
}

/*
 * A change made while the thread queues reaches whoever it makes
 * wait, both ways.
 */
static void test_set_priority_reaches_the_holder(void)
{
	struct eas_mutex m;
	struct eas_thread *saved = g_current_thread;

	eas_mutex_init(&m);
	g_current_thread = &threads[0];
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	block_on(&threads[2], &m); /* medium (20) */
	assert(threads[0].sched_priority == 20);

	/* The waiter is raised as it queues: the holder follows. */
	eas_thread_set_priority(&threads[2], 25);
	assert(threads[2].sched_priority == 25);
	assert(threads[0].sched_priority == 25);

	/* And lowered: the holder drops with it, but no further than
	 * its own base. */
	eas_thread_set_priority(&threads[2], 5);
	assert(threads[2].sched_priority == 5);
	assert(threads[0].sched_priority == 10);

	/* The release makes the waiter the holder; it gives the lock up. */
	assert(eas_mutex_unlock(&m) == 0);
	assert(m.holder == &threads[2]);
	g_current_thread = &threads[2];
	assert(eas_mutex_unlock(&m) == 0);
	eas_thread_set_priority(&threads[2], 20); /* back for the later tests */
	g_current_thread = saved;

	puts("  set priority reaches the holder OK");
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
	test_lock_when_free();
	test_recursive_lock();
	test_unlock_by_non_holder_rejected();
	test_lock_no_wait_when_held_by_another();
	test_lock_rejected_in_isr();
	test_lock_rejected_while_scheduler_locked();
	test_unlock_wakes_one_waiter();
	test_waiter_timeout_lifts_the_boost();
	test_unlock_wakes_highest_waiter();
	test_lock_rejected_without_current_thread();
	test_unlock_rejected_in_isr();
	test_inheritance_travels_the_chain();
	test_release_unwinds_the_chain();
	test_timeout_unwinds_the_chain();
	test_deadlock_cycle_terminates();
	test_priority_inheritance();
	test_deadlock_is_refused();
	test_deadlock_walk_terminates();
	test_set_priority_is_the_base();
	test_set_priority_reaches_the_holder();

	puts("All mutex tests passed.");
	return 0;
}
