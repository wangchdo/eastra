/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 exception frame and context-switch layout
 *
 * Threads run at EL1 with their own SP_EL1.  On an exception the
 * hardware keeps SP_EL1 (SPSel == 1), so the vector builds the frame
 * on the interrupted thread's stack -- exactly like the RISC-V port
 * (frame on the interrupted stack, sp saved into thread->sp only on
 * a context switch, C handler runs on the dedicated ISR stack).
 *
 * The frame, growing down from the top:
 *
 *   high addr  +-------------------+
 *   (top)      | x0  .. x1         |  x0..x29 stored as stp pairs,
 *              | x2  .. x3         |  x30 (LR) and elr/spsr_el1
 *              | ...               |  slots follow
 *              | x28 .. x29        |
 *              | x30               |  (LR)
 *              | elr_el1           |  (return PC for eret)
 *              | spsr_el1          |  (return state for eret)
 *              | (pad)             |  keeps the size a multiple of 16
 *   low addr   +-------------------+  <- sp saved in thread->sp
 *
 * The initial frame of a fresh thread is laid out the same way so the
 * first restore path works without special cases: elr points at the
 * entry trampoline, x0 carries the user argument and x19 carries the
 * entry function pointer.
 */

#ifndef ARM64_CONTEXT_H
#define ARM64_CONTEXT_H

/* Number of general registers spilled: x0..x30 = 31 */
#define ARM64_NGPR 31

/* Frame slots (bytes from the low end of the frame). */
#define ARM64_TF_X0   (0 * 8)
#define ARM64_TF_X2   (2 * 8)
#define ARM64_TF_X4   (4 * 8)
#define ARM64_TF_X6   (6 * 8)
#define ARM64_TF_X8   (8 * 8)
#define ARM64_TF_X10  (10 * 8)
#define ARM64_TF_X12  (12 * 8)
#define ARM64_TF_X14  (14 * 8)
#define ARM64_TF_X16  (16 * 8)
#define ARM64_TF_X18  (18 * 8)
#define ARM64_TF_X20  (20 * 8)
#define ARM64_TF_X22  (22 * 8)
#define ARM64_TF_X24  (24 * 8)
#define ARM64_TF_X26  (26 * 8)
#define ARM64_TF_X28  (28 * 8)
#define ARM64_TF_X30  (30 * 8)
#define ARM64_TF_ELR  (31 * 8)
#define ARM64_TF_SPSR (32 * 8)
/* The trailing pad slot keeps the frame a multiple of 16 bytes so the
 * sp below the frame stays ABI-aligned (AArch64 requires 16-byte sp
 * alignment, including while the C dispatcher runs on top of it). */
#define ARM64_TF_SIZE (34 * 8)

/* Byte offset of the sp field within struct eas_thread -- the frame
 * is stored below the interrupted sp, and the assembly trap entry
 * loads/stores thread->sp through this offset.  sp is the first member
 * so the offset is 0, independent of ABI or CONFIG_THREAD_NAME_SIZE. */
#define EAS_THREAD_SP_OFFSET 0

#ifndef __ASSEMBLER__

#include <stdint.h>
#include <stddef.h>
#include <eas/thread.h>

_Static_assert(offsetof(struct eas_thread, sp) == EAS_THREAD_SP_OFFSET,
	       "eas_thread.sp offset mismatch -- update EAS_THREAD_SP_OFFSET in arm64_context.h");

/**
 * @brief Entry trampoline reached by the first context restore.
 *
 * The initial frame's elr points here; x19 carries the entry function
 * pointer and x0 the user argument (both restored from the frame).
 * Forwards to the real entry and idles forever if it returns.
 */
void arm64_thread_entry_trampoline(void);

#endif /* __ASSEMBLER__ */

#endif /* ARM64_CONTEXT_H */
