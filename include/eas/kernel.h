/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel public entry point
 *
 * The arch boot code (head.S) calls eas_boot() after memory and the
 * boot stack are set up.  eas_boot() owns the startup order: it calls
 * the board hooks eas_board_init() and eas_board_main() at fixed
 * points around the kernel-side initialization, then enters the
 * scheduler via eas_kernel_start() (never returns on a real arch
 * port).
 *
 * Per-subsystem public APIs (threads, synchronization, timers) live
 * in their own headers under <eas/...>; include the ones you need.
 */

#ifndef EAS_KERNEL_H
#define EAS_KERNEL_H

#include <eas/arch.h>
#include <eas/thread.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---- Kernel critical sections -------------------------------------------*/

/**
 * @brief Enter a kernel critical section.
 *
 * Masks the interrupts the kernel shares state with (everything
 * registered through eas_irq_connect(), the kernel tick and the
 * context-switch machinery) via @ref arch_kernel_irq_lock.  Ports
 * with priority hardware mask only up to the kernel threshold,
 * leaving a fast tier live -- such an ISR must not call any kernel
 * API, and neither may code running under this lock be disturbed
 * by anything that would touch kernel state.  See <eas/arch.h>.
 *
 * Sections may nest freely; each eas_exit_critical() takes the key
 * its eas_enter_critical() returned.
 *
 * @return Opaque key for the matching eas_exit_critical().
 */
static inline unsigned int eas_enter_critical(void)
{
	return arch_kernel_irq_lock();
}

/**
 * @brief Leave a kernel critical section.
 *
 * @param key  Value returned by the matching eas_enter_critical().
 */
static inline void eas_exit_critical(unsigned int key)
{
	arch_kernel_irq_restore(key);
}

/* ---- Boot ----------------------------------------------------------------*/

/**
 * @brief Kernel C-level boot entry (target builds only).
 *
 * Called from the arch boot code (head.S) once BSS is cleared and the
 * boot stack is up.  Brings up the board hardware (eas_board_init),
 * initializes the kernel heap and kernel objects, then hands control
 * to the board application (eas_board_main).  Never returns.
 *
 * Compiled only when EAS_TARGET is defined (target builds); host-side
 * unit tests link init.c without it.
 */
void eas_boot(void);

/**
 * @brief Board hook: bring up board hardware.
 *
 * Called first by eas_boot().  Expected to initialize the interrupt
 * controller, the console UART and the interrupt-driven console
 * stream.  Kernel services (heap, scheduler, timers) are not
 * available yet.
 */
void eas_board_init(void);

/**
 * @brief Board hook: board application entry.
 *
 * Called last by eas_boot(), after the kernel heap and kernel objects
 * are initialized.  Expected to create the initial threads and call
 * eas_kernel_start(), which never returns on a real arch port.
 */
void eas_board_main(void);

/**
 * @brief CPU load over the last accounting window.
 *
 * Every tick is charged to the idle thread or to whoever else is
 * running; the returned percentage is the busy share of the last
 * full one-second window (0 before the first window completes).
 */
unsigned int eas_cpu_load_pct(void);

/**
 * @brief Enter the scheduler and start the first thread.
 *
 * Picks the highest-priority ready thread and performs the first
 * context switch via @ref arch_syscall_start.  Never returns on
 * a real arch port.
 */
void eas_kernel_start(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_KERNEL_H */
