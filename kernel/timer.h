/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef EAS_KERNEL_TIMER_H
#define EAS_KERNEL_TIMER_H

#include <eas/timer.h>

/**
 * @brief Initialize the kernel timer subsystem.
 *
 * Initializes the global timer list.  Must be called before any
 * eas_timer_start(); in particular before kclock_init(), which arms
 * the hardware tick.  Called from eas_kernel_init().
 */
void ktimer_init(void);

void ktimer_process(eas_tick_t ticks);

#endif /* EAS_KERNEL_TIMER_H */
