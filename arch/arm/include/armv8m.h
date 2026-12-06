/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARMv8-M Mainline extensions (Cortex-M33)
 *
 * The v8-M-only bits the port touches.  Everything else in the
 * Cortex-M programming model -- SCS, NVIC, SysTick, the exception
 * frame and the EXC_RETURN codes -- is shared with ARMv7-M and lives
 * in cortexm.h; include both when building for an ARMv8-M Mainline
 * core (CONFIG_ARMV8_M).
 *
 * TrustZone is not modeled: the kernel runs secure-only, exactly as
 * reset leaves the core.  The secure-fault status registers are
 * listed because the fault dump reports them; MSPLIM/PSPLIM have no
 * memory-mapped address -- they are MRS/MSR special registers, so
 * only the assembly boot path (head.S) touches them.
 */

#ifndef EAS_ARCH_ARM_ARMV8M_H
#define EAS_ARCH_ARM_ARMV8M_H

/* ---- Secure fault status (SCS, secure-only block) --------------- */

#define ARMV8M_SCB_SFSR 0xE000EDE4u /* secure fault status          */
#define ARMV8M_SCB_SFAR 0xE000EDE8u /* secure fault address         */

/** SFSR bits (sticky until written to clear). */
#define ARMV8M_SFSR_INVEP     (1u << 0) /* insecure MPU event        */
#define ARMV8M_SFSR_INVIS     (1u << 1) /* insecure state            */
#define ARMV8M_SFSR_INVER     (1u << 2) /* insecure exception return */
#define ARMV8M_SFSR_AUVIOL    (1u << 3) /* attribution unit violation */
#define ARMV8M_SFSR_INVTRAN   (1u << 4) /* invalid transition        */
#define ARMV8M_SFSR_LSPERR    (1u << 5) /* lazy state preservation   */
#define ARMV8M_SFSR_SFARVALID (1u << 6) /* SFAR holds a valid address */
#define ARMV8M_SFSR_LSERR     (1u << 7) /* lazy state error (sticky) */

#endif /* EAS_ARCH_ARM_ARMV8M_H */
