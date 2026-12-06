/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 interrupt masking, ISR context tracking, and arch IRQ hooks
 *
 * Two masking primitives, deliberately split:
 *
 *   arch_irq_lock()/arch_irq_restore() mask everything through
 *   PSTATE.I (DAIF) -- for sequences that must not be disturbed at
 *   all.  The key is the previous DAIF so the matching restore puts
 *   it back exactly.
 *
 *   arch_kernel_irq_lock()/arch_kernel_irq_restore() mask the
 *   interrupts the kernel shares state with, through the GIC
 *   CPU-interface priority mask (GICC_PMR = GIC_KERNEL_PMR): every
 *   kernel-enabled line and the timer PPI sit in the 0x10..0xF0
 *   band and are masked, while the priority-0 fast tier stays live
 *   (such an ISR must not call any kernel API -- see
 *   <eas/drivers/gic_v2.h>).  SVC
 *   syscalls are synchronous exceptions, unaffected by either
 *   mask, so yield-inside-a-kernel-lock traps immediately; the
 *   context switch happens inline on exception exit, at no priority
 *   the mask could block.  The key is the previous PMR value.
 *
 * g_isr_nest_count is incremented by the vector entry and decremented
 * on exit; arch_in_isr() reports it (eas_thread_sleep refuses to run
 * from ISR context).
 *
 * The arch IRQ hooks bridge the kernel IRQ API to the GIC.
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/irq.h>
#include <eas/drivers/gic_v2.h>
#include "sysreg.h"
#include "arm64_irq.h"

volatile unsigned int g_isr_nest_count;

unsigned int arch_irq_lock(void)
{
	unsigned int prev = ARM64_DAIF_GET();
	__asm__ volatile("msr daifset, #2" ::: "memory"); /* mask I */
	return prev;
}

void arch_irq_restore(unsigned int key)
{
	/* DAIF.I set in the key means interrupts were masked when
	 * arch_irq_lock() ran: re-mask.  Clear means they were enabled:
	 * unmask. */
	if (key & ARM64_DAIF_I)
		__asm__ volatile("msr daifset, #2" ::: "memory");
	else
		__asm__ volatile("msr daifclr, #2" ::: "memory");
}

bool arch_irq_enabled(void)
{
	return (ARM64_DAIF_GET() & ARM64_DAIF_I) == 0;
}

unsigned int arch_kernel_irq_lock(void)
{
	unsigned int prev = gic_pmr_get();

	gic_pmr_set(GIC_KERNEL_PMR);
	return prev;
}

void arch_kernel_irq_restore(unsigned int key)
{
	gic_pmr_set(key);
}

bool arch_kernel_irq_enabled(void)
{
	/* Unmasked operation runs at the init-time PMR (all
	 * priorities pass); a kernel critical section holds it down
	 * at GIC_KERNEL_PMR. */
	return gic_pmr_get() > GIC_KERNEL_PMR;
}

bool arch_in_isr(void)
{
	return g_isr_nest_count > 0;
}

/* ---- Arch IRQ hooks ------------------------------------------------------*/

/** Map a GIC interrupt id to a kernel IRQ number (-1 if unrouted). */
static int gic_id_to_irq(unsigned int id)
{
	if (id == ARM64_TIMER_PPI_ID)
		return EAS_IRQ_ARM_TIMER;
	if (id >= ARM64_GIC_SPI_BASE)
		return EAS_IRQ_ARM_EXT_BASE + (int)(id - ARM64_GIC_SPI_BASE);
	return -1;
}

int arch_irq_hw_to_irq(unsigned int hw_irq)
{
	return gic_id_to_irq(hw_irq);
}

int arch_irq_connect(unsigned int hw_irq, unsigned int prio)
{
	if (gic_id_to_irq(hw_irq) < 0)
		return -1;

	/* Into the kernel priority band before the enable, so the
	 * line is masked by kernel critical sections from its very
	 * first assertion (prio 0 = controller default -> lowest
	 * real kernel band value, never the fast tier). */
	gic_irq_set_priority(hw_irq, prio ? prio : 1);
	gic_irq_enable(hw_irq);
	return 0;
}

int arch_irq_disconnect(unsigned int hw_irq)
{
	if (gic_id_to_irq(hw_irq) < 0)
		return -1;
	gic_irq_disable(hw_irq);
	return 0;
}
