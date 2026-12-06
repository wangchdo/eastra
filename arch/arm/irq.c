/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARMv7-M interrupt control
 *
 * Two masking primitives, deliberately split:
 *
 *   arch_irq_lock()/arch_irq_restore() mask everything maskable
 *   through PRIMASK -- for sequences that must not be disturbed at
 *   all.  The key is the previous PRIMASK value, so nested locks
 *   restore correctly.
 *
 *   arch_kernel_irq_lock()/arch_kernel_irq_restore() mask the
 *   interrupts the kernel shares state with, through BASEPRI at
 *   CORTEXM_IRQ_LOCK_BASEPRI: kernel-registered NVIC lines, SysTick
 *   and PendSV are masked, while the priority-0 tier -- SVC (so
 *   yield syscalls inside a kernel lock still trap immediately)
 *   and board-wired fast ISRs that must not call kernel APIs --
 *   stays live.  The key is the previous BASEPRI value.  This pair
 *   backs the kernel's eas_enter_critical() sections.
 */

#include <errno.h>
#include <stdbool.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/arch.h>

#include "cortexm.h"
#include "cortexm_irq.h"

volatile unsigned int g_isr_nest_count;

unsigned int arch_irq_lock(void)
{
	unsigned int primask;

	__asm volatile("mrs %0, primask\n"
		       "cpsid i"
		       : "=r"(primask)
		       :
		       : "memory");
	return primask;
}

void arch_irq_restore(unsigned int key)
{
	__asm volatile("msr primask, %0" : : "r"(key) : "memory");
}

unsigned int arch_kernel_irq_lock(void)
{
	unsigned int basepri;
	unsigned int mask = CORTEXM_IRQ_LOCK_BASEPRI;

	__asm volatile("mrs %0, basepri\n"
		       "msr basepri, %1\n"
		       "isb"
		       : "=&r"(basepri)
		       : "r"(mask)
		       : "memory");
	return basepri;
}

void arch_kernel_irq_restore(unsigned int key)
{
	__asm volatile("msr basepri, %0\n"
		       "isb"
		       :
		       : "r"(key)
		       : "memory");
}

bool arch_kernel_irq_enabled(void)
{
	unsigned int basepri;

	__asm volatile("mrs %0, basepri" : "=r"(basepri));
	return basepri == 0;
}

bool arch_irq_enabled(void)
{
	unsigned int primask;

	__asm volatile("mrs %0, primask" : "=r"(primask));
	return primask == 0;
}

bool arch_in_isr(void)
{
	return g_isr_nest_count > 0;
}

/* ---------------- kernel IRQ plumbing --------------------------- */

/** DT 'interrupts' cells carry the 0-based NVIC external number;
 *  kernel IRQ = EAS_IRQ_ARM_EXT_BASE + nvic. */
int arch_irq_hw_to_irq(unsigned int hw_irq)
{
	if (hw_irq >= CONFIG_NR_IRQS - EAS_IRQ_ARM_EXT_BASE)
		return -EINVAL;
	return EAS_IRQ_ARM_EXT_BASE + hw_irq;
}

int arch_irq_connect(unsigned int hw_irq, unsigned int prio)
{
	if (hw_irq >= CONFIG_NR_IRQS - EAS_IRQ_ARM_EXT_BASE)
		return -EINVAL;

	cortexm_irq_nvic_set_prio(hw_irq, prio ? prio : 1);
	cortexm_irq_nvic_enable(hw_irq);
	return 0;
}

int arch_irq_disconnect(unsigned int hw_irq)
{
	if (hw_irq >= CONFIG_NR_IRQS - EAS_IRQ_ARM_EXT_BASE)
		return -EINVAL;

	cortexm_irq_nvic_disable(hw_irq);
	return 0;
}
