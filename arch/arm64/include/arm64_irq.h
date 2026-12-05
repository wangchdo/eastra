/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 IRQ number mapping
 *
 * Maps the sources the port cares about into the kernel's flat IRQ
 * number space (see <eas/irq.h>):
 *
 *   EAS_IRQ_ARM_TIMER   (0)   the generic timer: the virtual one
 *                              (CNTV, GIC PPI id 27) with
 *                              ARM64_TIMER_VIRT, else the physical
 *                              one (CNTP, id 30)
 *   EAS_IRQ_ARM_EXT_BASE(16)  GIC SPIs; GIC id 32 maps to IRQ 16
 *
 * GIC PPI ids (16..31) other than the timer are not routed.
 */

#ifndef ARM64_IRQ_H
#define ARM64_IRQ_H

#include <eas/config.h>

#define EAS_IRQ_ARM_TIMER    0
#define EAS_IRQ_ARM_EXT_BASE 16
#define ARM64_GIC_SPI_BASE   32

/** GIC PPI id of the timer arch/arm64/timer.c drives. */
#ifdef CONFIG_ARM64_TIMER_VIRT
#define ARM64_TIMER_PPI_ID 27
#else
#define ARM64_TIMER_PPI_ID 30
#endif

#endif /* ARM64_IRQ_H */
