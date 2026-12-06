/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Host build stub for <arch_irq.h>
 *
 * Host unit tests have no real architecture port.  Provide a
 * EAS_CLOCK_IRQ fallback so kernel/clock.c compiles.
 */

#ifndef EAS_ARCH_IRQ_H
#define EAS_ARCH_IRQ_H

#define EAS_CLOCK_IRQ 0

#endif
