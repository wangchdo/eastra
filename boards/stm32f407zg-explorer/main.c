/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ALIENTEK Explorer STM32F407ZGT6 board main entry
 *
 * Board hook called by eas_boot() after eas_board_init().  Creates
 * the main thread and starts the scheduler.  The scheduler never
 * returns.
 */

#include <eas/config.h>
#include <eas/sys/printk.h>

#include <eas/app.h>
#include <eas/init.h>

#include <eas/drivers/gpio.h>
#include <eas/thread.h>
#include <eas/clock.h>
#include <eas/arch.h>
#include <eas/kernel.h>

#ifdef CONFIG_ETH_STM32
#include <generated/dt_devices.h>
#endif

static struct eas_thread g_main_thread;
static char g_main_stack[CONFIG_MAIN_STACK_SIZE];

#ifdef CONFIG_ETH_STM32
/** Thread-context Ethernet hardware fact: the PHY hard-reset
 *  release.  The PHY release timing must run in thread context --
 *  eas_board_init() runs before the scheduler, where
 *  eas_thread_sleep() is unavailable.  Registered as a SYSTEM-level
 *  EAS_SYS_INIT entry: the stack init (prio 30) has run, the late
 *  DT phase (eas_dt, prio 50) and the deployment config (prio 60)
 *  follow.
 *
 *  @return 0 on success. */
static int board_eth_phy_release(void)
{
	/* Release the PHY from the hard reset asserted by
	 * eas_board_init(): the YT8512C needs the pulse held long
	 * enough (the RC on the line stretches it anyway) and then
	 * ~100 ms to come alive before the first MDIO access.  This
	 * runs in thread context so the settle delays ride the kernel
	 * tick -- eas_board_init() predates the scheduler. */
	eas_thread_sleep(20);
	gpio_set(DT_GPIOD, 3u, true);
	eas_thread_sleep(100);
	return 0;
}
EAS_SYS_INIT(board_eth_phy_release, SYSTEM, 40);
#endif

static void main_entry(void *arg)
{
	(void)arg;

	printk("[eastra] main_entry... (armv7-m @ 168 MHz)\n");

	/* SYSTEM-level EAS_SYS_INIT entries: thread-context subsystem
	 * bring-up -- here the net chain (stack init, this board's PHY
	 * release, the late DT phase, the deployment config), ordered
	 * by prio. */
	eas_init_run_level(EAS_INIT_SYSTEM);

	/* APP-level entries (sample auto-starts), then the linked
	 * application's main() (the weak default below makes app-less
	 * builds link; the shell stays available either way). */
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
	 * tick handler is registered before the timer fires. */

	eas_thread_create(&g_main_thread, "main", EAS_THREAD_PRIO_MAIN, g_main_stack,
			  sizeof(g_main_stack), main_entry, NULL);

	eas_kernel_start();

	/* Should never reach here. */
	for (;;)
		arch_cpu_idle();
}
