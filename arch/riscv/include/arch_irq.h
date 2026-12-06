/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Architecture IRQ number mapping (RISC-V)
 *
 * Defines EAS_CLOCK_IRQ -- the IRQ number the kernel clock subsystem
 * registers its tick handler against.  Also pulls in the full RISC-V
 * IRQ number layout via <riscv_irq.h>.
 *
 * Each architecture port provides this header (named arch_irq.h)
 * via its include path.  Host builds provide a stub with
 * EAS_CLOCK_IRQ = 0.
 */

#ifndef EAS_ARCH_IRQ_H
#define EAS_ARCH_IRQ_H

#include <riscv_irq.h>

#define EAS_CLOCK_IRQ EAS_IRQ_RISCV_M_TIMER

#endif /* EAS_ARCH_IRQ_H */
