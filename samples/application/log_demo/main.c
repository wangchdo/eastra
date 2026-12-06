/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Logging subsystem exercise (application sample)
 *
 * Fires messages from every context the subsystem claims to
 * support: the main thread, a workqueue callback, and a one-shot
 * tick-timer ISR; then floods the ring to demonstrate that
 * overflow drops (and counts) instead of blocking or corrupting.
 */

#include <stdbool.h>
#include <stdint.h>

#include <eas/app.h>
#include <eas/config.h>
#include <eas/log.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <eas/timer.h>
#include <eas/work.h>

EAS_LOG_REGISTER(demo, 4);

static struct eas_work demo_work;
static struct eas_timer demo_timer;
static volatile bool timer_fired;

static void demo_work_fn(void *arg)
{
	(void)arg;
	EAS_LOG_INF(demo, "hello from the workqueue thread");
	EAS_LOG_DBG(demo, "work context can log at dbg too");
}

static void demo_timer_fn(void *arg)
{
	(void)arg;
	/* Tick-timer callbacks run in ISR context: this must not
	 * block, and must not touch the console. */
	EAS_LOG_WRN(demo, "hello from a timer ISR (deferred)");
	timer_fired = true;
}

static void logdemo_run(void)
{
	printk("logdemo: levels from the main thread\n");
	EAS_LOG_ERR(demo, "error level message (%d)", 1);
	EAS_LOG_WRN(demo, "warning level message (%d)", 2);
	EAS_LOG_INF(demo, "info level message (%d)", 3);
	EAS_LOG_DBG(demo, "debug level message (%d)", 4);

	printk("logdemo: workqueue context\n");
	eas_work_init(&demo_work, demo_work_fn, NULL);
	eas_work_submit(&demo_work);
	eas_thread_sleep(100);

	printk("logdemo: timer-ISR context\n");
	timer_fired = false;
	eas_timer_init(&demo_timer, demo_timer_fn, NULL);
	eas_timer_start(&demo_timer, 50);
	unsigned wait = 100;

	while (!timer_fired && wait--)
		eas_thread_sleep(10);

	printk("logdemo: flood (ring smaller than the burst; drops are counted)\n");
	for (unsigned i = 0; i < 100u; i++)
		EAS_LOG_INF(demo,
			    "flood message %u of 100, padded to give the ring a workout 0123456789",
			    i);
	eas_thread_sleep(300);

	printk("logdemo: done -- try 'log list', 'log level demo off', 'log stats'\n");
}

/* Application entry (eas/app.h): overrides the board's weak
 *  main() -- runs the demo sequence once with the system up (it
 *  sleeps briefly between phases, before the idle loop). */
int main(void)
{
	logdemo_run();
	return 0;
}
