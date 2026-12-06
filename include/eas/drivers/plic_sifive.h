/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SiFive platform-level interrupt controller (PLIC) interface
 *
 * The controller is a DT instance (compatible "riscv,plic0",
 * drivers/intc/plic_sifive.c): reg gives the register block and
 * riscv,ndev the number of external sources, and dt_init_early()
 * brings the instance up before the first device that takes an
 * interrupt line.
 *
 * What is declared here is the interface the architecture port uses:
 * arch_irq_connect()/arch_irq_disconnect() gate and prioritize lines
 * (arch/riscv/irq.c), and the machine-external trap entry calls
 * plic_dispatch() (arch/riscv/trap.c).  Per-source handlers live in
 * the kernel's IRQ table, under the numbers of <riscv_irq.h>.
 *
 * One controller is in use at a time: the functions below act on the
 * instance brought up most recently.
 */

#ifndef EAS_DRIVERS_PLIC_SIFIVE_H
#define EAS_DRIVERS_PLIC_SIFIVE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Number of external sources the controller has (riscv,ndev);
 *  source ids run 1..plic_num_sources()-1. */
unsigned int plic_num_sources(void);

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
 * @brief Dispatch all pending external IRQs via eas_irq_dispatch().
 *
 * Claims each pending source, translates it to a kernel IRQ number
 * (eas_irq_from_plic), dispatches it, and completes it.
 */
void plic_dispatch(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_PLIC_SIFIVE_H */
