/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SiFive platform-level interrupt controller (PLIC) driver
 *
 * Minimal machine-mode PLIC support: per-source priority, per-hart
 * enable bits, and claim/complete.  Per-source handlers are dispatched
 * through the kernel's eas_irq_dispatch() (see <eas/irq.h>), so the
 * PLIC driver keeps no handler table of its own -- drivers register
 * with the kernel IRQ table through eas_irq_connect(), which
 * arch/riscv/irq.c routes to plic_set_priority()/plic_irq_enable().
 *
 * The controller is a DT instance (compatible "riscv,plic0",
 * plic_sifive.dt.jinja2): the node's reg is the register block and
 * riscv,ndev the number of external sources.  plic_sifive_device_init()
 * brings it up; whether the hart listens to its line at all is the
 * port's business (mie.MEIE, arch/riscv/irq.c), as it is for the
 * timer's (mie.MTIE, arch/riscv/clint.c).
 */

#include <eas/device.h>
#include <eas/drivers/plic_sifive.h>
#include <eas/irq.h>
#include <sys_io.h>

#include "plic_sifive_prv.h"
#include "riscv_csr.h"
#include "riscv_irq.h"

/* The controller in use: the instance brought up most recently. */
static uintptr_t plic_base;
static uint32_t plic_ndev;

/* PLIC MMIO registers from plic_base: one priority word per source,
 * then per hart an enable bitmap, a threshold and the claim/complete
 * register. */
#define PLIC_PRIORITY(i)      (plic_base + 0x0UL + 4UL * (i))
#define PLIC_MENABLE(hart)    (plic_base + 0x2000UL + (hart) * 0x100UL)
#define PLIC_MTHRESHOLD(hart) (plic_base + 0x200000UL + (hart) * 0x2000UL)
#define PLIC_MCLAIM(hart)     (plic_base + 0x200004UL + (hart) * 0x2000UL)

#define PLIC_MAX_PRIORITY 10

int plic_sifive_device_init(struct device *dev)
{
	const struct plic_sifive_config *cfg = dev->config;
	unsigned long hart = r_mhartid();

	plic_base = cfg->base;
	plic_ndev = cfg->ndev;

	/* Disable and zero-prioritize all sources. */
	for (uint32_t i = 0; i < plic_ndev; i++) {
		sys_write32(PLIC_PRIORITY(i), 0);
	}
	for (uint32_t i = 0; i < (plic_ndev + 31) / 32; i++) {
		sys_write32(PLIC_MENABLE(hart) + 4 * i, 0);
	}
	sys_write32(PLIC_MTHRESHOLD(hart), 0);

	dev->state |= EAS_DEVICE_STATE_READY;
	return 0;
}

unsigned int plic_num_sources(void)
{
	return plic_ndev;
}

void plic_set_priority(uint32_t irq, uint32_t priority)
{
	if (irq >= plic_ndev)
		return;
	if (priority > PLIC_MAX_PRIORITY)
		priority = PLIC_MAX_PRIORITY;
	/* Priority registers are global (not per-hart). */
	sys_write32(PLIC_PRIORITY(irq), priority);
}

void plic_irq_enable(uint32_t irq)
{
	if (irq >= plic_ndev)
		return;
	unsigned long hart = r_mhartid();
	uintptr_t en_reg = PLIC_MENABLE(hart) + 4 * (irq / 32);
	uint32_t bit = 1U << (irq % 32);
	sys_write32(en_reg, sys_read32(en_reg) | bit);
}

void plic_irq_disable(uint32_t irq)
{
	if (irq >= plic_ndev)
		return;
	unsigned long hart = r_mhartid();
	uintptr_t en_reg = PLIC_MENABLE(hart) + 4 * (irq / 32);
	uint32_t bit = 1U << (irq % 32);
	sys_write32(en_reg, sys_read32(en_reg) & ~bit);
}

/** Claim the highest-pending external source for the current hart;
 *  0 when none is pending. */
static uint32_t plic_claim(void)
{
	unsigned long hart = r_mhartid();
	return sys_read32(PLIC_MCLAIM(hart));
}

/** Signal the PLIC that IRQ @p irq has been served. */
static void plic_complete(uint32_t irq)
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
