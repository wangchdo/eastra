#include "test_host.h"
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <eas/clock.h>
#include <eas/mm.h>
#include <eas/mutex.h>
#include <eas/sched.h>
#include <eas/semaphore.h>
#include <eas/thread.h>
#include <clock.h>
#include "init.h"
#include <sched.h>
#include <timer.h>

/* Priorities specific to this file (relative order only); the
 * suite-runner vocabulary (LOW/MEDIUM/HIGH/EXTRA) lives in
 * test_host.h. */
#define TEST_PRIO_WORKER       15 /* default worker under test          */
#define TEST_PRIO_UNDER_WORKER 8  /* below WORKER: runs after      */
#define TEST_PRIO_BOOST        40 /* set_priority raise target           */
#define TEST_PRIO_TOP          50 /* top of the file's range              */

static struct eas_thread threads[6];
static char stacks[6][4096];
static char heap_region[32 * 1024];

static void worker(void *arg)
{
	(void)arg;
}

static void process_ticks(eas_tick_t ticks)
{
	/* Mirrors clock_tick_handler(): the delay list is driven
	 * directly by the tick, no scheduler ktimer in between. */
	kclock_tick_inc(ticks);
	ksched_tick();
	ktimer_process(eas_tick_get());
}

static void test_sleep_blocks_and_wakes(struct eas_thread *high, struct eas_thread *medium)
{
	eas_tick_t start = eas_tick_get();
	eas_tick_t duration = EAS_MS_TO_TICKS(25);

	assert(duration > 1);
	assert(g_current_thread == high);

	eas_thread_sleep(25);

	assert(g_current_thread == medium);
	assert(!ksched_thread_is_ready(high));
	assert(high->expire_ticks == start + duration);

	process_ticks(duration - 1);
	assert(g_current_thread == medium);
	assert(!ksched_thread_is_ready(high));

	process_ticks(1);
	assert(g_current_thread == high);
	assert(ksched_thread_is_ready(high));
}

static void test_sleepers_wake_by_deadline(struct eas_thread *high, struct eas_thread *medium,
					   struct eas_thread *low)
{
	eas_tick_t start = eas_tick_get();
	eas_tick_t high_duration = EAS_MS_TO_TICKS(50);
	eas_tick_t medium_duration = EAS_MS_TO_TICKS(20);

	assert(high_duration > medium_duration);

	eas_thread_sleep(50);
	assert(g_current_thread == medium);
	assert(high->expire_ticks == start + high_duration);

	eas_thread_sleep(20);
	assert(g_current_thread == low);
	assert(medium->expire_ticks == start + medium_duration);

	process_ticks(medium_duration - 1);
	assert(g_current_thread == low);
	assert(!ksched_thread_is_ready(high));
	assert(!ksched_thread_is_ready(medium));

	process_ticks(1);
	assert(g_current_thread == medium);
	assert(!ksched_thread_is_ready(high));
	assert(ksched_thread_is_ready(medium));

	process_ticks(high_duration - medium_duration);
	assert(g_current_thread == high);
	assert(ksched_thread_is_ready(high));
}

static void test_sleep_zero_yields_without_blocking(struct eas_thread *current)
{
	eas_tick_t expire_ticks = current->expire_ticks;

	eas_thread_sleep(0);

	assert(g_current_thread == current);
	assert(ksched_thread_is_ready(current));
	assert(current->expire_ticks == expire_ticks);
}

static void test_sleep_rejected_while_scheduler_locked(struct eas_thread *current)
{
	eas_tick_t expire_ticks = current->expire_ticks;

	eas_sched_lock();
	eas_thread_sleep(10);

	assert(g_current_thread == current);
	assert(ksched_thread_is_ready(current));
	assert(current->expire_ticks == expire_ticks);

	eas_sched_unlock();
}

static void test_sleep_rejected_in_isr(struct eas_thread *current)
{
	eas_tick_t expire_ticks = current->expire_ticks;

	eas_host_set_isr(true);
	eas_thread_sleep(10);
	eas_host_set_isr(false);

	assert(g_current_thread == current);
	assert(ksched_thread_is_ready(current));
	assert(current->expire_ticks == expire_ticks);
}

static void test_only_thread_sleeps_until_deadline(struct eas_thread *current,
						   struct eas_thread *other1,
						   struct eas_thread *other2)
{
	eas_tick_t duration = EAS_MS_TO_TICKS(1);

	assert(duration > 0);

	ksched_remove_from_ready(other1);
	ksched_remove_from_ready(other2);
	eas_thread_sleep(1);

	assert(g_current_thread == g_idle_thread);
	assert(!ksched_thread_is_ready(current));

	process_ticks(duration);
	assert(g_current_thread == current);
	assert(ksched_thread_is_ready(current));
}

/* ---- lifecycle -----------------------------------------------------------*/

/* All lifecycle tests run with high (threads[1], prio 30) as the
 * current thread; the fixture above leaves only high on the ready
 * queue (medium/low are orphaned by the sleep tests), so every test
 * creates its own fresh victims in threads[3..5]. */

static void test_suspend_resume_other_thread(struct eas_thread *current)
{
	struct eas_thread *victim = eas_thread_create(&threads[3], "victim", TEST_PRIO_WORKER,
						      stacks[3], sizeof(stacks[3]), worker, NULL);
	assert(victim != NULL);
	assert(ksched_thread_is_ready(victim));

	eas_thread_suspend(victim);

	assert(ksched_thread_is_stopped(victim));
	assert(!ksched_thread_is_ready(victim));
	assert(g_current_thread == current); /* 15 < 30: caller unaffected */

	eas_thread_resume(victim);

	assert(!ksched_thread_is_stopped(victim));
	assert(ksched_thread_is_ready(victim));
	assert(g_current_thread == current); /* no preemption from prio 15 */

	ksched_remove_from_ready(victim);

	puts("  suspend/resume other thread OK");
}

static void test_suspend_current_switches_away(struct eas_thread *high)
{
	struct eas_thread *self = eas_thread_create(&threads[3], "self", TEST_PRIO_WORKER,
						    stacks[3], sizeof(stacks[3]), worker, NULL);
	assert(self != NULL);
	g_current_thread = self;

	eas_thread_suspend(self);

	/* Switched to the best remaining thread; parked on the way. */
	assert(g_current_thread == high);
	assert(ksched_thread_is_stopped(self));

	eas_thread_resume(self); /* 15 < 30: readied, no switch */
	assert(ksched_thread_is_ready(self));
	ksched_remove_from_ready(self);

	puts("  suspend current switches away OK");
}

static void test_suspend_current_drops_preemption_lock(struct eas_thread *high)
{
	struct eas_thread *self = eas_thread_create(&threads[3], "self2", TEST_PRIO_WORKER,
						    stacks[3], sizeof(stacks[3]), worker, NULL);
	assert(self != NULL);
	g_current_thread = self;

	eas_sched_lock();
	eas_sched_lock();
	eas_thread_suspend(self);

	/* The lock cannot survive a self-suspend: it would park every
	 * future wake-up (and keep the thread parked on resume). */
	assert(!eas_sched_locked());
	assert(g_current_thread == high);
	assert(ksched_thread_is_stopped(self));

	eas_thread_resume(self);
	ksched_remove_from_ready(self);

	puts("  suspend current drops preemption lock OK");
}

static void test_delete_other_thread_reclaims_heap(void)
{
	struct eas_heap_info before;
	struct eas_heap_info after;

	assert(eas_malloc_info(&before) == 0);

	struct eas_thread *dyn =
		eas_thread_create(NULL, "dyn", TEST_PRIO_WORKER, NULL, 2048, worker, NULL);
	assert(dyn != NULL);
	assert(ksched_thread_is_ready(dyn));

	eas_thread_delete(dyn);

	assert(!ksched_thread_is_ready(dyn));
	assert(!ksched_thread_is_stopped(dyn));
	assert(eas_malloc_info(&after) == 0);
	assert(after.nalloc == before.nalloc); /* TCB + stack freed synchronously */
	assert(after.used == before.used);

	puts("  delete other thread reclaims heap OK");
}

static void test_delete_blocked_waiter_heals_ipc_lists(void)
{
	struct eas_sem sem;

	eas_sem_init(&sem, 0, 1);

	struct eas_thread *victim = eas_thread_create(&threads[4], "waiter", TEST_PRIO_WORKER,
						      stacks[4], sizeof(stacks[4]), worker, NULL);
	assert(victim != NULL);

	/* Stage the victim as if blocked in a timed eas_sem_take():
	 * state_node on the delay list, wait_node on the semaphore. */
	ksched_remove_from_ready(victim);
	ksched_add_to_delay(victim, EAS_MS_TO_TICKS(100));
	mlist_append(&sem.waiters, &victim->wait_node);
	assert(ksched_thread_is_delayed(victim));
	assert(!mlist_is_empty(&sem.waiters));

	eas_thread_delete(victim);

	/* Both lists healed, thread gone from every queue. */
	assert(mlist_is_empty(&sem.waiters));
	assert(!ksched_thread_is_delayed(victim));
	assert(!ksched_thread_is_ready(victim));
	assert(!ksched_thread_is_stopped(victim));

	puts("  delete blocked waiter heals IPC lists OK");
}

static void test_delete_releases_held_mutex(struct eas_thread *high)
{
	struct eas_mutex m;

	eas_mutex_init(&m);

	struct eas_thread *victim = eas_thread_create(&threads[4], "holder", TEST_PRIO_WORKER,
						      stacks[4], sizeof(stacks[4]), worker, NULL);
	struct eas_thread *waiter = eas_thread_create(&threads[5], "mw", TEST_PRIO_UNDER_WORKER,
						      stacks[5], sizeof(stacks[5]), worker, NULL);
	assert(victim != NULL);
	assert(waiter != NULL);

	/* The victim takes the mutex (swap current so the real lock
	 * path records it as the holder). */
	struct eas_thread *saved = g_current_thread;
	g_current_thread = victim;
	assert(eas_mutex_lock(&m, EAS_MUTEX_NO_WAIT) == 0);
	g_current_thread = saved;

	/* Stage the waiter as blocked on the held mutex. */
	ksched_remove_from_ready(waiter);
	mlist_append(&m.waiters, &waiter->wait_node);
	assert(m.holder == victim);

	eas_thread_delete(victim);

	/* Mutex force-released: it goes to the waiter, which owns it from
	 * here on and is readied (8 < 30: no preemption of the deleting
	 * thread). */
	assert(m.holder == waiter);
	assert(m.lock_count == 1);
	assert(ksched_thread_is_ready(waiter));
	assert(mlist_is_empty(&m.waiters));
	assert(g_current_thread == high);

	/* The waiter gives it up in turn. */
	g_current_thread = waiter;
	assert(eas_mutex_unlock(&m) == 0);
	assert(m.holder == NULL);
	g_current_thread = high;

	ksched_remove_from_ready(waiter);

	puts("  delete releases held mutex OK");
}

static void test_exit_parks_for_reaper(struct eas_thread *high)
{
	struct eas_heap_info before;
	struct eas_heap_info after;

	assert(eas_malloc_info(&before) == 0);

	struct eas_thread *dyn =
		eas_thread_create(NULL, "dying", TEST_PRIO_TOP, NULL, 2048, worker, NULL);
	assert(dyn != NULL);
	/* Priority 50 outranks high: creation preempted into dyn. */
	assert(g_current_thread == dyn);

	eas_thread_exit((void *)(intptr_t)0x1234);

	assert(g_current_thread == high); /* switched away */
	assert(!ksched_thread_is_ready(dyn));

	/* Normally done by the idle thread. */
	kthread_reap();

	assert(eas_malloc_info(&after) == 0);
	assert(after.nalloc == before.nalloc);
	assert(after.used == before.used);

	puts("  exit parks for reaper OK");
}

static void test_exit_drops_preemption_lock(struct eas_thread *high)
{
	struct eas_thread *self = eas_thread_create(&threads[3], "self3", TEST_PRIO_WORKER,
						    stacks[3], sizeof(stacks[3]), worker, NULL);
	assert(self != NULL);
	g_current_thread = self;

	eas_sched_lock();
	eas_thread_exit(NULL);

	assert(!eas_sched_locked());
	assert(g_current_thread == high);

	kthread_reap(); /* static storage: dropped, not freed */

	puts("  exit drops preemption lock OK");
}

static void test_set_priority_takes_preemption_point(struct eas_thread *high)
{
	struct eas_thread *slow = eas_thread_create(&threads[3], "slow", TEST_PRIO_EXTRA, stacks[3],
						    sizeof(stacks[3]), worker, NULL);
	assert(slow != NULL);
	assert(g_current_thread == high); /* 5 < 30: creation did not preempt */

	eas_thread_set_priority(slow, TEST_PRIO_BOOST);

	/* Raising a ready thread above the caller must preempt now,
	 * not at some later yield. */
	assert(g_current_thread == slow);

	eas_thread_set_priority(slow, TEST_PRIO_EXTRA);
	assert(g_current_thread == slow); /* self-demotion: no switch yet */

	eas_sched_yield();
	assert(g_current_thread == high);

	ksched_remove_from_ready(slow);

	puts("  set priority takes preemption point OK");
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

	assert(low != NULL);
	assert(high != NULL);
	assert(medium != NULL);
	assert(ksched_pick_next() == high);

	g_current_thread = NULL;
	eas_sched_yield();
	assert(g_current_thread == high);

	test_sleep_blocks_and_wakes(high, medium);
	test_sleepers_wake_by_deadline(high, medium, low);
	test_sleep_zero_yields_without_blocking(high);
	test_sleep_rejected_while_scheduler_locked(high);
	test_sleep_rejected_in_isr(high);
	test_only_thread_sleeps_until_deadline(high, medium, low);

	/* Lifecycle: heap-backed threads need the default heap. */
	assert(eas_malloc_init(heap_region, sizeof(heap_region)) == 0);

	test_suspend_resume_other_thread(high);
	test_suspend_current_switches_away(high);
	test_suspend_current_drops_preemption_lock(high);
	test_delete_other_thread_reclaims_heap();
	test_delete_blocked_waiter_heals_ipc_lists();
	test_delete_releases_held_mutex(high);
	test_exit_parks_for_reaper(high);
	test_exit_drops_preemption_lock(high);
	test_set_priority_takes_preemption_point(high);

	ksched_remove_from_ready(high);
	assert(ksched_pick_next() == g_idle_thread);

	puts("All thread sleep tests passed.");
	return 0;
}
