/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel initialization and boot
 *
 * eas_kernel_init() brings up the per-subsystem kernel objects and
 * eas_kernel_start() enters the scheduler.  In target builds this
 * file also hosts eas_boot(), the C-level boot entry the arch boot
 * code (head.S) calls: it owns the startup order and invokes the
 * board hooks (eas_board_init / eas_board_main) at the fixed points
 * between kernel-side initialization steps.  Host-side unit tests
 * link this file for the service APIs only (they compile without
 * EAS_TARGET), so the boot code is compiled out there.
 */

#include <stddef.h>

#include <eas/config.h>
#include <eas/init.h>
#include <eas/kernel.h>
#include <eas/arch.h>
#include <eas/sys/printk.h>
#include "init.h"
#include "thread.h"
#include "sched.h"
#include "clock.h"
#include "timer.h"
#ifdef CONFIG_WORKQUEUE
#include "work.h"
#endif

/* ---- Boot (target builds only) -------------------------------------------*/

#ifdef EAS_TARGET

#include <eas/mm.h>

/* Heap bounds carved out by the board's linker script. */
extern char __heap_start__[];
extern char __heap_end__[];

/* ---- EAS_SYS_INIT levels (see include/eas/init.h) ----------------------*/

/* Per-level bounds emitted by the board linker scripts. */
extern const struct eas_init_entry __eas_init_EARLY_start__[];
extern const struct eas_init_entry __eas_init_PRE_SCHED_start__[];
extern const struct eas_init_entry __eas_init_SYSTEM_start__[];
extern const struct eas_init_entry __eas_init_APP_start__[];
extern const struct eas_init_entry __eas_init_end__[];

static const struct eas_init_entry *const eas_init_levels[] = {
	__eas_init_EARLY_start__,  __eas_init_PRE_SCHED_start__,
	__eas_init_SYSTEM_start__, __eas_init_APP_start__,
	__eas_init_end__,
};

void eas_init_run_level(enum eas_init_level level)
{
	const struct eas_init_entry *entry;

	for (entry = eas_init_levels[level]; entry < eas_init_levels[level + 1]; entry++) {
		int rc = entry->fn();

		if (rc != 0)
			printk("[init] %s failed: %d\n", entry->name, rc);
	}
}

void eas_boot(void)
{
	/* Board bring-up: interrupt controller, console UART.  No
	 * kernel services may be used here yet. */
	eas_board_init();

	/* EARLY EAS_SYS_INIT entries: console is up, no heap and
	 * no kernel objects yet. */
	eas_init_run_level(EAS_INIT_EARLY);

#ifdef CONFIG_MALLOC_DEFAULT_HEAP
	/* Kernel heap over the region reserved by the linker script
	 * (which decides where that is -- internal RAM on most boards,
	 * CCM where the SoC has one). */
	eas_malloc_init(__heap_start__, (size_t)(__heap_end__ - __heap_start__));
#endif

	/* Kernel objects: timer, scheduler, clock.  The order is owned
	 * here so no board can get it wrong (e.g. the clock tick handler
	 * must be registered before the hardware timer is armed and the
	 * scheduler starts). */
	eas_kernel_init();

	/* PRE_SCHED EAS_SYS_INIT entries: kernel objects exist, the
	 * scheduler is not running yet (static threads may be
	 * created). */
	eas_init_run_level(EAS_INIT_PRE_SCHED);

	/* Board application: create the initial threads and enter the
	 * scheduler (never returns on a real arch port). */
	eas_board_main();
}

#endif /* EAS_TARGET */

/* ---- Init ---------------------------------------------------------------*/

void eas_kernel_init(void)
{
	ktimer_init();
	ksched_init();
#ifdef CONFIG_WORKQUEUE
	/* After ksched_init (thread creation needs the scheduler
	 * structures), before kclock_init (the first tick must find
	 * the workqueue ready). */
	kwork_init();
#endif
	kclock_init();
}

void eas_kernel_start(void)
{
	struct eas_thread *first = ksched_pick_next();
	if (first == NULL)
		return;

	arch_syscall_start(first);
}
