/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GIC-400 interrupt controller (internal interface)
 *
 * QEMU virt places the GIC Distributor at 0x08000000 and the CPU
 * interface at 0x08010000.  gic_init() brings both up for a
 * non-secure GIC-400 (group 1 only); gic_irq_enable/disable() gate
 * individual SPIs; gic_ack()/gic_eoi() bracket per-interrupt
 * handling.
 *
 * Priority scheme (mirrors the ARMv7-M port's NVIC tiers): kernel
 * prio numbers 1..15 program IPR bytes 0x10..0xF0; everything the
 * kernel enables (arch_irq_connect() and the timer PPI) sits in
 * that band.  Priority 0 -- the reset default -- is the fast tier:
 * a board-wired line enabled at priority 0 keeps running inside
 * kernel critical sections (GICC_PMR masking), and such an ISR
 * must not call any kernel API for exactly that reason.
 */

#ifndef ARM64_GIC_H
#define ARM64_GIC_H

#include <stdint.h>
#include <stdbool.h>

/**
 * @brief GICC_PMR value set by kernel critical sections
 *        (arch_kernel_irq_lock()).
 *
 * The CPU interface signals only interrupts whose priority is
 * numerically lower than PMR, so 0x10 masks the whole kernel band
 * (0x10..0xF0) while leaving the priority-0 fast tier live.
 */
#define GIC_KERNEL_PMR 0x10u

void gic_init(void);
void gic_irq_enable(unsigned int id);
void gic_irq_disable(unsigned int id);

/**
 * @brief Print what the GIC says about itself, for the log.
 *
 * One line: the number of interrupts the distributor reports and the
 * timer PPI's priority as read back.  For bring-up on a board
 * without a debugger -- gic_init() runs before the console exists,
 * so a board hook calls this once its console is up.  Whether the
 * timer interrupt is delivered at all is something only the running
 * tick proves.
 */
void gic_report(void);

/**
 * @brief Program a line's priority.
 *
 * @param id   GIC interrupt id (PPI or SPI).
 * @param prio Kernel-level priority number (0 = highest); written
 *             into the IPR byte MSBs like the ARMv7-M port
 *             ((prio & 0xF) << 4).  Call before enabling the line.
 */
void gic_irq_set_priority(unsigned int id, unsigned int prio);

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

/** GIC "no pending interrupt" id (the IAR's low 10 bits all ones). */
#define GIC_SPURIOUS_ID 1023u

/** Read the acknowledge register; returns the pending interrupt id
 *  (or 1023, the spurious id, when none is pending). */
unsigned int gic_ack(void);

/** Signal end-of-interrupt for @p id. */
void gic_eoi(unsigned int id);

#endif /* ARM64_GIC_H */
