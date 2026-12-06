/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Clock internals (kernel-private)
 *
 * The monotonic tick counter is updated by the kernel's own timer IRQ
 * handler, registered in kclock_init().  The handler calls
 * kclock_tick_inc() and then arch_timer_rearm() (declared in <eas/arch.h>,
 * supplied by the arch port) to schedule the next deadline.
 *
 * EAS_CLOCK_IRQ is the IRQ number the clock subsystem registers
 * against; it is defined by the architecture's <arch_irq.h>
 * (included via the build's arch include path).
 */

#ifndef EAS_KERNEL_CLOCK_H
#define EAS_KERNEL_CLOCK_H

#include <eas/clock.h>
#include <eas/irq.h>
#include <arch_irq.h>

/**
 * @brief Advance the tick counter by @p ticks.
 *
 * Called from the kernel clock ISR.  Safe to call from ISR context.
 *
 * @param ticks  Number of elapsed ticks (usually 1).
 */
void kclock_tick_inc(eas_tick_t ticks);

/**
 * @brief Initialize the kernel clock subsystem.
 *
 * Registers the tick handler for EAS_CLOCK_IRQ and calls
 * arch_timer_init() to program the initial deadline and enable the
 * hardware timer interrupt.  Called from eas_kernel_init().
 */
void kclock_init(void);

#endif /* EAS_KERNEL_CLOCK_H */
