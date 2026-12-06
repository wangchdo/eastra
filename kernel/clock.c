/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel clock implementation
 *
 * The kernel clock subsystem owns the monotonic tick counter and
 * registers a timer-IRQ handler via eas_irq_attach().  When the
 * timer fires, the handler advances the tick counter and calls the
 * arch-supplied arch_timer_rearm() to schedule the next deadline.
 *
 * The counter is a plain volatile; on a single-hart system the only
 * writer is the timer ISR and readers are thread context, so no atomic
 * is needed.
 */

#include <eas/config.h>
#include <eas/clock.h>
#include <eas/irq.h>
#include <eas/arch.h>
#include <stddef.h>
#include "clock.h"
#include "sched.h"
#include "timer.h"

/* ---- Tick counter --------------------------------------------------------*/

static volatile eas_tick_t g_tick_count;

void kclock_tick_inc(eas_tick_t ticks)
{
	g_tick_count += ticks;
}

eas_tick_t eas_tick_get(void)
{
	return g_tick_count;
}

/* ---- Timer IRQ handler ---------------------------------------------------*/

/**
 * @brief Timer interrupt handler registered to the kernel IRQ table.
 *
 * Advances the tick counter and rearms the hardware timer for the next
 * tick period.  Called from interrupt context.
 */
static void clock_tick_handler(int irq, void *arg)
{
	(void)irq;
	(void)arg;
	kclock_tick_inc(1);
	/* Sleepers first (their deadlines are already past), then
	 * user timers.  The delay list used to ride a 1-tick
	 * self-rearming ktimer -- with it gone, a tick without sleepers
	 * or timers costs just the counter bump and rearm. */
	ksched_tick();
	ktimer_process(eas_tick_get());
	arch_timer_rearm();
}

/* ---- Init ----------------------------------------------------------------*/

/**
 * @brief Initialize the kernel clock and register the tick handler.
 *
 * Called from eas_kernel_init().  Registers clock_tick_handler() for
 * the architecture's timer IRQ so that eas_irq_dispatch(timer_irq)
 * advances the tick counter, then calls arch_timer_init() to program
 * the initial deadline and enable the hardware timer interrupt.  The
 * handler is registered before the timer is armed so the first tick
 * is never lost.
 */
void kclock_init(void)
{
	eas_irq_attach(EAS_CLOCK_IRQ, clock_tick_handler, NULL);
	arch_timer_init();
}
