/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V CPU idle
 *
 * arch_cpu_idle() is called by the idle thread when there is no ready
 * work.  It executes @c wfi so the hart halts until the next interrupt
 * (timer or external), lowering dynamic power.  Interrupts must be
 * enabled for @c wfi to ever wake -- the idle thread runs with
 * interrupts enabled.
 */

#include <eas/config.h>
#include <eas/arch.h>

void arch_cpu_idle(void)
{
	__asm__ volatile("wfi" ::: "memory");
}
