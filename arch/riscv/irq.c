/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V interrupt masking, ISR context tracking, and arch IRQ hooks
 *
 * arch_irq_lock() / arch_irq_restore() / arch_irq_enabled() manipulate
 * the machine-mode global interrupt enable (mstatus.MIE).  The "key"
 * returned by arch_irq_lock() is the previous mstatus so the matching
 * restore can put it back exactly -- enabling nesting and conditional
 * unmasking.
 *
 * These are not nestable by themselves: arch_irq_lock() unconditionally
 * clears MIE; arch_irq_restore(key) writes back @p key.  Callers that
 * need nesting count themselves and only call restore when the count
 * hits zero.
 *
 * arch_in_isr() queries a nesting counter that the trap vector
 * (trap_vector.S) increments on entry and decrements before mret.  Any
 * non-zero depth means we are executing inside an interrupt/exception
 * handler.
 *
 * The arch IRQ hooks (arch_irq_hw_to_irq / arch_irq_connect /
 * arch_irq_disconnect) bridge the kernel IRQ API to the PLIC driver
 * (drivers/intc/plic_sifive.c).
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/irq.h>
#include <eas/drivers/plic_sifive.h>
#include "riscv_csr.h"
#include "riscv_encoding.h"
#include "riscv_irq.h"

/*
 * Trap nesting depth.  Incremented by g_trap_vector on entry,
 * decremented before mret.  Accessed from assembly so it is a plain
 * global (no static); volatile because it's modified from asm and read
 * from C.
 */
volatile unsigned int g_isr_nest_count;

unsigned int arch_irq_lock(void)
{
	unsigned long prev = r_mstatus();
	RISCV_CSR_CLEAR(mstatus, MSTATUS_MIE);
	return (unsigned int)prev;
}

void arch_irq_restore(unsigned int key)
{
	/* Restore the previous MIE state by writing the saved mstatus back.
	 * Only the MIE bit is meaningful to callers; the other fields of
	 * mstatus we leave untouched by OR-ing the saved MIE bit in or
	 * clearing it. */
	if (key & MSTATUS_MIE)
		RISCV_CSR_SET(mstatus, MSTATUS_MIE);
	else
		RISCV_CSR_CLEAR(mstatus, MSTATUS_MIE);
}

bool arch_irq_enabled(void)
{
	return (r_mstatus() & MSTATUS_MIE) != 0;
}

unsigned int arch_kernel_irq_lock(void)
{
	/* Machine mode offers no threshold masking that covers the
	 * CLINT timer and the PLIC externals together: the PLIC's
	 * per-hart threshold register gates only external sources,
	 * so a kernel critical section would still be preemptible
	 * by the timer tick.  The kernel lock therefore masks
	 * globally, exactly like the hard lock (the ARMv7-M port,
	 * which has BASEPRI, provides the tiered variant). */
	return arch_irq_lock();
}

void arch_kernel_irq_restore(unsigned int key)
{
	arch_irq_restore(key);
}

bool arch_kernel_irq_enabled(void)
{
	/* The kernel lock is the global MIE mask on this port. */
	return arch_irq_enabled();
}

bool arch_in_isr(void)
{
	return g_isr_nest_count > 0;
}

/* ---- Arch IRQ hooks (see <eas/irq.h>) -----------------------------------*/

int arch_irq_hw_to_irq(unsigned int hw_irq)
{
	/* hw_irq is a PLIC source id (1..plic_num_sources()-1). */
	if (hw_irq == 0 || hw_irq >= plic_num_sources())
		return -1;
	return eas_irq_from_plic(hw_irq);
}

int arch_irq_connect(unsigned int hw_irq, unsigned int prio)
{
	if (hw_irq == 0 || hw_irq >= plic_num_sources())
		return -1;

	/* The hart's gate for everything the PLIC forwards (mie.MEIE),
	 * opened with the first line connected.  What still gates all
	 * interrupts globally is mstatus.MIE, set by the scheduler's
	 * first mret. */
	RISCV_CSR_SET(mie, MIE_MEIE);

	/* prio 0 means "controller default" -- the PLIC never interrupts
	 * at priority 0, so use the lowest real priority instead. */
	plic_set_priority(hw_irq, prio ? prio : 1);
	plic_irq_enable(hw_irq);
	return 0;
}

int arch_irq_disconnect(unsigned int hw_irq)
{
	if (hw_irq == 0 || hw_irq >= plic_num_sources())
		return -1;

	plic_irq_disable(hw_irq);
	return 0;
}
