/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Cortex-M architecture IRQ number mapping
 *
 * Kernel IRQ numbers in the Cortex-M port.  SysTick (a system
 * exception, not an NVIC line) owns slot 1; external devices start
 * at 16 with their NVIC number as the offset.
 */

#ifndef EAS_ARCH_ARM_CORTEXM_IRQ_H
#define EAS_ARCH_ARM_CORTEXM_IRQ_H

#ifdef __cplusplus
extern "C" {
#endif

/** Reserved (unused). */
#define EAS_IRQ_ARM_RESERVED 0

/** SysTick exception (kernel clock). */
#define EAS_IRQ_ARM_SYS_TICK 1

/** First kernel IRQ backed by an NVIC external line. */
#define EAS_IRQ_ARM_EXT_BASE 16

#ifdef __cplusplus
}
#endif

#endif /* EAS_ARCH_ARM_CORTEXM_IRQ_H */
