/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief TC397 TFT board main entry
 *
 * Board hook called by eas_boot() after eas_board_init().  Creates
 * the main thread and starts the scheduler.  The scheduler never
 * returns.
 */

#include <eas/config.h>
#include <eas/sys/printk.h>

#include <eas/app.h>
#include <eas/init.h>

#include <eas/thread.h>
#include <eas/clock.h>
#include <eas/arch.h>
#include <eas/kernel.h>

static struct eas_thread g_main_thread;
static char g_main_stack[CONFIG_MAIN_STACK_SIZE];

static void main_entry(void *arg)
{
	(void)arg;

	printk("\n[eastra] main_entry...\n");

	/* SYSTEM-level EAS_SYS_INIT entries: thread-context subsystem
	 * bring-up -- here the net chain (stack init, the late DT
	 * phase with the e1000, the deployment config), ordered by
	 * prio.  Then APP-level entries (sample auto-starts) and the
	 * linked application's main(). */
	eas_init_run_level(EAS_INIT_SYSTEM);
	eas_init_run_level(EAS_INIT_APP);
	if (main() != 0)
		printk("[eastra] main failed\n");

	for (;;) {
		eas_thread_sleep(5000);
	}
}

/* Overridden by the linked application (see main_entry); the weak
 * default makes app-less builds link. */
__attribute__((weak)) int main(void)
{
	return 0;
}

void eas_board_main(void)
{
	/* eas_boot() has already run eas_kernel_init(), so the clock
	 * tick handler is registered before the timer fires.  Here we
	 * just create the first threads and start the scheduler. */

	if (eas_thread_create(&g_main_thread, "main", EAS_THREAD_PRIO_MAIN, g_main_stack,
			      sizeof(g_main_stack), main_entry, NULL) == NULL) {
		printk("[eastra] main context allocation failed\n");
		return;
	}

	eas_kernel_start();

	/* Should never reach here. */
	for (;;)
		arch_cpu_idle();
}
