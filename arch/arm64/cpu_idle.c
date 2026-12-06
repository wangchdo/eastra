/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 CPU idle
 *
 * arch_cpu_idle() executes wfi: the core halts until the next
 * interrupt (generic timer or PL011).  Interrupts must be enabled
 * for wfi to ever wake -- the idle thread runs with interrupts
 * enabled.
 */

#include <eas/config.h>
#include <eas/arch.h>

void arch_cpu_idle(void)
{
	__asm__ volatile("wfi" ::: "memory");
}
