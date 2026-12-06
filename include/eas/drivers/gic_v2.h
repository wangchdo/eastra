/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM GIC-400 interrupt controller driver (GICv2)
 *
 * The controller is a DT instance (compatible "arm,gic-400",
 * drivers/intc/gic_v2.c): the node's two reg entries give the
 * distributor and the CPU-interface base addresses, and
 * dt_init_early() brings the instance up before the first device
 * that takes an interrupt line.
 *
 * What is declared here is the interface the architecture port uses:
 * the exception entry acknowledges and completes interrupts with
 * gic_ack()/gic_eoi(), arch_irq_connect() gates and prioritizes
 * lines, and kernel critical sections mask through the CPU-interface
 * priority mask (gic_pmr_set()/gic_pmr_get()).
 *
 * Priority scheme (mirrors the ARMv7-M port's NVIC tiers): kernel prio
 * numbers 1..15 program IPR bytes 0x10..0xF0; everything the kernel
 * enables (arch_irq_connect()) sits in that band.  Priority 0 -- the
 * reset default -- is the fast tier: a board-wired line enabled at
 * priority 0 keeps running inside kernel critical sections (GICC_PMR
 * masking), and such an ISR must not call any kernel API for exactly
 * that reason.
 *
 * One controller is in use at a time: the functions below act on the
 * instance brought up most recently.
 */

#ifndef EAS_DRIVERS_GIC_V2_H
#define EAS_DRIVERS_GIC_V2_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief GICC_PMR value set by kernel critical sections
 *        (arch_kernel_irq_lock()).
 *
 * The CPU interface signals only interrupts whose priority is
 * numerically lower than PMR, so 0x10 masks the whole kernel band
 * (0x10..0xF0) while leaving the priority-0 fast tier live.
 */
#define GIC_KERNEL_PMR 0x10u

/** GIC "no pending interrupt" id (the IAR's low 10 bits all ones). */
#define GIC_SPURIOUS_ID 1023u

/**
 * @brief The CPU-interface base address of the controller in use.
 *
 * The second reg entry of its DT node, set when the instance is
 * brought up.  Published for the context-switch exit path
 * (arch/arm64/vector.S), which releases the kernel priority mask by
 * writing GICC_PMR in assembly, where no C call is possible.
 */
extern uintptr_t gic_v2_cpu_base;

/** Enable the line @p id (a PPI or an SPI); a PPI is per-CPU and an
 *  SPI is routed to CPU 0 first. */
void gic_irq_enable(unsigned int id);

/** Disable the line @p id. */
void gic_irq_disable(unsigned int id);

/**
 * @brief Program a line's priority.
 *
 * @param id   GIC interrupt id (PPI or SPI).
 * @param prio Kernel-level priority number (0 = highest); written
 *             into the IPR byte MSBs like the ARMv7-M port
 *             ((prio & 0xF) << 4).  Call before enabling the line.
 */
void gic_irq_set_priority(unsigned int id, unsigned int prio);

/**
 * @brief Print what the GIC says about itself, for the log.
 *
 * One line: the number of interrupts the distributor reports, read
 * back from its type register.  For bring-up on a board without a
 * debugger -- the instance comes up before the console exists, so a
 * board calls this once its console is up.
 */
void gic_report(void);

/** Read the current CPU-interface priority mask (GICC_PMR). */
unsigned int gic_pmr_get(void);

/**
 * @brief Write the CPU-interface priority mask (GICC_PMR).
 *
 * Serializes with a DSB+ISB: the write travels over the bus to the
 * GIC, and the barrier guarantees the new mask is in effect at the
 * next instruction, keeping the lock's masked window closed.
 */
void gic_pmr_set(unsigned int pmr);

/** Read the acknowledge register; returns the pending interrupt id
 *  (or GIC_SPURIOUS_ID when none is pending or the interface would
 *  not hand one out). */
unsigned int gic_ack(void);

/** Signal end-of-interrupt for @p id. */
void gic_eoi(unsigned int id);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_GIC_V2_H */
