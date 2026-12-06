/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V PLIC (Platform-Level Interrupt Controller) interface
 *
 * Minimal PLIC driver: priority, enable, claim/complete, and dispatch.
 *
 * Per-source handlers are registered with the kernel's eas_irq_attach()
 * using IRQ numbers obtained from eas_irq_from_plic(irq) -- the PLIC
 * driver itself no longer keeps a handler table.  See <eas/irq.h> and
 * <riscv_irq.h>.
 */

#ifndef RISCV_PLIC_H
#define RISCV_PLIC_H

#include <stdint.h>
#include <eas/config.h>

/*
 * Platform-Level Interrupt Controller.
 * PLIC_BASE and PLIC_IRQ_NUM are board-specific (CONFIG_PLIC_BASE /
 * CONFIG_PLIC_IRQ_NUM).
 */
#define PLIC_BASE    CONFIG_PLIC_BASE
#define PLIC_IRQ_NUM CONFIG_PLIC_IRQ_NUM

/* PLIC MMIO register offsets from PLIC_BASE. */
#define PLIC_PRIORITY(hart)   (PLIC_BASE + 0x0UL)
#define PLIC_PENDING          (PLIC_BASE + 0x1000UL)
#define PLIC_MENABLE(hart)    (PLIC_BASE + 0x2000UL + (hart) * 0x100UL)
#define PLIC_MTHRESHOLD(hart) (PLIC_BASE + 0x200000UL + (hart) * 0x2000UL)
#define PLIC_MCLAIM(hart)     (PLIC_BASE + 0x200004UL + (hart) * 0x2000UL)

#define PLIC_MAX_PRIORITY 10

/**
 * @brief Initialize the PLIC: disable and de-prioritize all sources,
 *        then enable the machine external interrupt (mie.MEIE).
 */
void plic_init(void);

/**
 * @brief Set the priority of an IRQ source (0 = disabled).
 */
void plic_set_priority(uint32_t irq, uint32_t priority);

/**
 * @brief Enable an IRQ source for the current hart.
 */
void plic_irq_enable(uint32_t irq);

/**
 * @brief Disable an IRQ source for the current hart.
 */
void plic_irq_disable(uint32_t irq);

/**
 * @brief Claim the highest-pending external IRQ for the current hart.
 * @return IRQ id, or 0 if none pending.
 */
uint32_t plic_claim(void);

/**
 * @brief Signal the PLIC that IRQ @p irq has been served.
 */
void plic_complete(uint32_t irq);

/**
 * @brief Dispatch all pending external IRQs via eas_irq_dispatch().
 *
 * Claims each pending source, translates it to a kernel IRQ number
 * (eas_irq_from_plic), dispatches it, and completes it.
 */
void plic_dispatch(void);

#endif /* RISCV_PLIC_H */
