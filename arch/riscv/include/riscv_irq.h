/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V IRQ number mapping
 *
 * Maps the RISC-V machine-mode interrupt causes (timer, software,
 * external) and the PLIC's external IRQ sources into the kernel's flat
 * IRQ number space (see <eas/irq.h>).
 *
 * Layout:
 *
 *   EAS_IRQ_RISCV_M_SOFTWARE  (0)   machine software interrupt (MSIP)
 *   EAS_IRQ_RISCV_M_TIMER     (1)   machine timer interrupt (mtimecmp)
 *   EAS_IRQ_RISCV_M_EXTERNAL  (2)   machine external interrupt (PLIC)
 *   EAS_IRQ_RISCV_EXT_BASE    (16)  first PLIC source IRQ (PLIC id 1..N)
 *
 * The trap handler reads mcause, translates the cause code to one of
 * the EAS_IRQ_RISCV_* constants, and calls eas_irq_dispatch().  For
 * external interrupts, the PLIC driver claims the source id and adds
 * EAS_IRQ_RISCV_EXT_BASE to dispatch the per-source handler.
 */

#ifndef RISCV_IRQ_H
#define RISCV_IRQ_H

/*
 * Local interrupt cause indices (not the raw mcause values; these are
 * compact indices into the kernel IRQ table for the three machine-mode
 * local interrupts the port cares about).
 */
#define EAS_IRQ_RISCV_M_SOFTWARE 0
#define EAS_IRQ_RISCV_M_TIMER    1
#define EAS_IRQ_RISCV_M_EXTERNAL 2

/*
 * PLIC external source IRQs start here.  PLIC source id 0 means "no
 * interrupt pending", so valid source ids are 1..N.  We map PLIC id X
 * to kernel IRQ (EAS_IRQ_RISCV_EXT_BASE + X).  Leave a gap (3..15) for
 * future local interrupt causes.
 */
#define EAS_IRQ_RISCV_EXT_BASE 16

/**
 * @brief Translate a PLIC source id to a kernel IRQ number.
 */
static inline int eas_irq_from_plic(unsigned int plic_id)
{
	return EAS_IRQ_RISCV_EXT_BASE + (int)plic_id;
}

/**
 * @brief Translate a kernel IRQ number back to a PLIC source id.
 *
 * Returns 0 (the PLIC "no source" value) if @p irq is not in the
 * external range.
 */
static inline unsigned int eas_irq_to_plic(int irq)
{
	if (irq < EAS_IRQ_RISCV_EXT_BASE)
		return 0;
	return (unsigned int)(irq - EAS_IRQ_RISCV_EXT_BASE);
}

#endif /* RISCV_IRQ_H */
