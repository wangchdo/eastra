/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Architecture IRQ number mapping (ARMv7-M)
 *
 * Defines EAS_CLOCK_IRQ -- the kernel IRQ number the clock subsystem
 * registers its tick handler against.  Each architecture port
 * provides this header via its include path; host builds provide a
 * stub.
 */

#ifndef EAS_ARCH_IRQ_H
#define EAS_ARCH_IRQ_H

#include "cortexm_irq.h"

#define EAS_CLOCK_IRQ EAS_IRQ_ARM_SYS_TICK

#endif /* EAS_ARCH_IRQ_H */
