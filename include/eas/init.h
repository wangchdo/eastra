/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Linker-section boot-time initialization (EAS_SYS_INIT)
 *
 * Non-driver code registers itself into the boot sequence with
 * @ref EAS_SYS_INIT: each invocation emits a @c eas_init_entry
 * into a @c .eas.init.<level>.P_<prio> section.  The linker script
 * gathers the sections level by level (priority ascending) between
 * per-level symbols, and the kernel walks them at the fixed points:
 *
 *  - @c EARLY:      eas_boot(), right after eas_board_init() -- no
 *                   heap and no kernel objects.  The generated DT
 *                   bring-up owns the first two priorities:
 *                   dt_init_early() (0) brings up the early driver
 *                   instances, the console UART included, and
 *                   dt_console_init() (1) selects the console and
 *                   prints the boot banner -- so entries from prio 2
 *                   on may printk.
 *  - @c PRE_SCHED:  after eas_kernel_init(), before the scheduler
 *                   starts -- kernel objects exist, threads may be
 *                   created but not run yet.
 *  - @c SYSTEM:     the main thread, once the console and scheduler
 *                   are up -- subsystems needing thread context (may
 *                   sleep): the logging drain thread (5), the shell
 *                   (10), the net chain (30 stack / 40 board NIC
 *                   facts / 50 late DT phase / 60 deployment config).
 *  - @c APP:        the main thread, right before main() -- module
 *                   auto-starts; N entries may coexist.
 *
 * Priority bands inside a level (convention, not enforced):
 * 0-9 core services, 10-19 interactive, 20-29 free, 30-69 the net
 * chain and friends, 70+ modules and product auto-starts.
 *
 * Driver instances do NOT use this mechanism: they keep the
 * devicetree-generated bring-up (dt_init_early/dt_init_late, ordered
 * by the phandle dependency graph -- see scripts/dt/gen_dt.py).
 *
 * Ordering inside a level is the @p prio argument, a decimal literal
 * 0-999 without leading zeros or sign (e.g. @c 40); the linker's
 * SORT() over the three wildcard widths runs 0-9, 10-99, 100-999 in
 * ascending numeric order.  Entries are @c const and land in flash.
 *
 * A library carrying entries must be linked WHOLE_ARCHIVE, same rule
 * as the shell command table: nothing references the entry objects,
 * so a plain archive would drop them.
 */

#ifndef EAS_KERNEL_INIT_ENTRIES_H
#define EAS_KERNEL_INIT_ENTRIES_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Entry emitted by @ref EAS_SYS_INIT. */
struct eas_init_entry {
	/** The registered initialization function. */
	int (*fn)(void);
	/** Its name, for boot-time failure diagnostics. */
	const char *name;
};

/** Boot levels, in execution order (see file comment). */
enum eas_init_level {
	EAS_INIT_EARLY,
	EAS_INIT_PRE_SCHED,
	EAS_INIT_SYSTEM,
	EAS_INIT_APP,
	EAS_INIT_LEVEL_COUNT,
};

/**
 * @brief Register a boot-time initialization function.
 *
 * @param _fn     Initialization function (@c int fn(void)).  It runs
 *                once at the given level; a nonzero return is printed
 *                on the console and the boot continues.
 * @param _level  Level token: @c EARLY, @c PRE_SCHED, @c SYSTEM or
 *                @c APP.  Anything else fails the link (the linker
 *                script asserts no unconsumed @c .eas.init.* input).
 * @param _prio   Priority within the level: decimal literal 0-999,
 *                no leading zeroes, no sign, no arithmetic (it is
 *                stringified into the section name for SORT()).
 */
#define EAS_SYS_INIT(_fn, _level, _prio)                                                \
	__attribute__((used, section(".eas.init." #_level                               \
				     ".P_" #_prio))) static const struct eas_init_entry \
		__eas_init_entry_##_fn = {                                              \
			.fn = (_fn),                                                    \
			.name = #_fn,                                                   \
	}

/**
 * @brief Run every entry registered at @p level.
 *
 * Called by the kernel and the board main thread at the fixed boot
 * points; not for manual use.
 */
void eas_init_run_level(enum eas_init_level level);

#ifdef __cplusplus
}
#endif

#endif /* EAS_KERNEL_INIT_ENTRIES_H */
