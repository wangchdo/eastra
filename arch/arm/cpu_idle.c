/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Cortex-M CPU idle
 *
 * WFI parks the core until the next interrupt (tick or device).
 * PRIMASK state is untouched, so masked-interrupt callers stay
 * masked.
 *
 * Boards whose SoC gates the CPU clock in WFI select
 * CONFIG_ARM_IDLE_NO_WFI: there the SysTick tick source freezes with
 * the core asleep and, with no other pending interrupt, nothing ever
 * wakes it -- the nRF5340 behaves exactly like that (its SysTick
 * counts the gated CPU clock; Nordic's own stacks move the OS tick
 * to the always-on LFCLK RTC for this reason).  Spinning in the idle
 * thread keeps the tick alive at the cost of idle power.
 */

#include <eas/config.h>
#include <eas/arch.h>

void arch_cpu_idle(void)
{
#ifdef CONFIG_ARM_IDLE_NO_WFI
	/* The tick source dies with the CPU clock here; spin with
	 * interrupts enabled until the tick moves to an always-on
	 * timer. */
	__asm volatile("nop" : : : "memory");
#else
	__asm volatile("wfi" : : : "memory");
#endif
}
