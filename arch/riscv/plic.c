/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V PLIC driver
 *
 * Minimal machine-mode PLIC support: per-source priority, per-hart
 * enable bits, and claim/complete.  Per-source handlers are dispatched
 * through the kernel's eas_irq_dispatch() (see <eas/irq.h>), so the
 * PLIC driver no longer keeps its own handler table -- drivers register
 * directly with the kernel IRQ table using eas_irq_from_plic(id).
 */

#include <eas/config.h>
#include "plic.h"
#include "sys_io.h"
#include "riscv_csr.h"
#include "riscv_encoding.h"
#include "riscv_irq.h"

#include <eas/irq.h>

void plic_init(void)
{
	unsigned long hart = r_mhartid();

	/* Disable and zero-prioritize all sources. */
	for (uint32_t i = 0; i < PLIC_IRQ_NUM; i++) {
		sys_write32(PLIC_PRIORITY(0) + 4 * i, 0);
	}
	for (uint32_t i = 0; i < (PLIC_IRQ_NUM + 31) / 32; i++) {
		sys_write32(PLIC_MENABLE(hart) + 4 * i, 0);
	}
	sys_write32(PLIC_MTHRESHOLD(hart), 0);

	/* Enable the machine external interrupt source.  mie.MEIE gates
	 * PLIC delivery to the hart; mstatus.MIE (set later by the
	 * scheduler's first mret) gates all interrupts globally. */
	RISCV_CSR_SET(mie, MIE_MEIE);
}

void plic_set_priority(uint32_t irq, uint32_t priority)
{
	if (irq >= PLIC_IRQ_NUM)
		return;
	if (priority > PLIC_MAX_PRIORITY)
		priority = PLIC_MAX_PRIORITY;
	/* Priority registers are global (not per-hart). */
	sys_write32(PLIC_PRIORITY(0) + 4 * irq, priority);
}

void plic_irq_enable(uint32_t irq)
{
	if (irq >= PLIC_IRQ_NUM)
		return;
	unsigned long hart = r_mhartid();
	uintptr_t en_reg = PLIC_MENABLE(hart) + 4 * (irq / 32);
	uint32_t bit = 1U << (irq % 32);
	sys_write32(en_reg, sys_read32(en_reg) | bit);
}

void plic_irq_disable(uint32_t irq)
{
	if (irq >= PLIC_IRQ_NUM)
		return;
	unsigned long hart = r_mhartid();
	uintptr_t en_reg = PLIC_MENABLE(hart) + 4 * (irq / 32);
	uint32_t bit = 1U << (irq % 32);
	sys_write32(en_reg, sys_read32(en_reg) & ~bit);
}

uint32_t plic_claim(void)
{
	unsigned long hart = r_mhartid();
	return sys_read32(PLIC_MCLAIM(hart));
}

void plic_complete(uint32_t irq)
{
	unsigned long hart = r_mhartid();
	sys_write32(PLIC_MCLAIM(hart), irq);
}

void plic_dispatch(void)
{
	uint32_t irq;
	while ((irq = plic_claim()) != 0) {
		/* Translate PLIC source id to kernel IRQ number and let the
		 * kernel dispatch table route it to the registered handler. */
		eas_irq_dispatch(eas_irq_from_plic(irq));
		plic_complete(irq);
	}
}
