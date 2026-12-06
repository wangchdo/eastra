/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Cortex-M thread context layout
 *
 * Cortex-M hardware pushes the basic frame (r0-r3, r12, lr, pc, xpsr)
 * onto the thread stack (PSP) on exception entry.  The software part
 * saved by PendSV extends it with the callee-saved registers
 * r4-r11, so the full frame stored per thread is 16 words:
 *
 *   sp +  0 .. 31   r4 .. r11        (saved/restored by PendSV)
 *   sp + 32         r0               (hardware frame starts)
 *   sp + 36         r1
 *   sp + 38         r2               (word indices, see below)
 *   sp + 40         r3
 *   sp + 44         r12
 *   sp + 48         lr
 *   sp + 52         pc
 *   sp + 56         xpsr
 *
 * The kernel is compiled with -mfloat-abi=soft, so no FPU context
 * (s16-s31 / EXT frame) ever exists.
 */

#ifndef EAS_ARCH_ARM_CORTEXM_CONTEXT_H
#define EAS_ARCH_ARM_CORTEXM_CONTEXT_H

#include <eas/thread.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Software frame word slots (sp[0] = r4). */
#define CORTEXM_CSW_R4  0
#define CORTEXM_CSW_R5  1
#define CORTEXM_CSW_R6  2
#define CORTEXM_CSW_R7  3
#define CORTEXM_CSW_R8  4
#define CORTEXM_CSW_R9  5
#define CORTEXM_CSW_R10 6
#define CORTEXM_CSW_R11 7

/** Hardware (basic) frame word slots, continuing after the
 *  software frame. */
#define CORTEXM_CHW_R0  8
#define CORTEXM_CHW_R1  9
#define CORTEXM_CHW_R2  10
#define CORTEXM_CHW_R3  11
#define CORTEXM_CHW_R12 12
#define CORTEXM_CHW_LR  13
#define CORTEXM_CHW_PC  14
#define CORTEXM_CHW_PSR 15

/**
 * Hardware-only (basic) frame word slots.  Used by handlers that see
 * only the hardware-stacked frame (SVC, faults): no software frame
 * precedes it, so the indices start at 0.
 */
#define CORTEXM_HW_R0  0
#define CORTEXM_HW_R1  1
#define CORTEXM_HW_R2  2
#define CORTEXM_HW_R3  3
#define CORTEXM_HW_R12 4
#define CORTEXM_HW_LR  5
#define CORTEXM_HW_PC  6
#define CORTEXM_HW_PSR 7

/** Total frame size in words (r4-r11 + basic frame). */
#define CORTEXM_FRAME_WORDS 16

/** xPSR value for a newly built thread frame: Thumb state set. */
#define CORTEXM_INITIAL_XPSR 0x01000000u

/* The PendSV handler saves/restores the thread sp through the first
 * member of struct eas_thread, like the other arch ports. */
#define EAS_THREAD_SP_OFFSET 0
_Static_assert(offsetof(struct eas_thread, sp) == EAS_THREAD_SP_OFFSET,
	       "struct eas_thread.sp must stay at offset 0");

/** Thread first-entry trampoline (naked; r4 = arg, r5 = entry). */
void cortexm_thread_entry_trampoline(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_ARCH_ARM_CORTEXM_CONTEXT_H */
