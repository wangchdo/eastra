/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V trap frame and context-switch layout
 *
 * All context switches happen inside the trap handler: a thread
 * requests a switch with @c ecall, the trap vector spills the full
 * register set onto the thread's stack, the C handler decides the
 * next thread, and the trap vector restores registers from the next
 * thread's saved frame before @c mret.
 *
 * The saved frame on a thread's stack, growing down from the top, is:
 *
 *   high addr  +-------------------+
 *   (top)      | ra                |  caller-saved
 *              | t0                |
 *              | ...               |
 *              | t6                |
 *              | a0                |
 *              | ...               |
 *              | a7                |  (16 caller-saved regs)
 *              | s0                |  callee-saved
 *              | ...               |
 *              | s11               |  (12 callee-saved regs)
 *              | mepc              |  (return PC for mret)
 *              | mstatus           |  (return status for mret)
 *   low addr   +-------------------+  <- sp saved in thread->sp
 *
 * The initial frame of a freshly-created thread is laid out the same
 * way so the first trap-restore path (entered via arch_syscall_start)
 * works without special cases: @c mepc points at the entry trampoline,
 * @c s0 carries the entry function pointer, and @c s1 carries the
 * user argument.
 *
 * Frame slots are XLEN-sized (4 bytes on RV32, 8 on RV64), so the
 * layout auto-scales with the selected register width.
 */

#ifndef RISCV_CONTEXT_H
#define RISCV_CONTEXT_H

#ifndef __ASSEMBLER__
#include <stdint.h>
#include <stddef.h>
#include <eas/thread.h>
#endif

#include "riscv_encoding.h" /* RISCV_REGSZ, SZREG */

/* Number of caller-saved registers spilled: ra + t0..t6 + a0..a7 = 16 */
#define RISCV_NCALLER 16
/* Number of callee-saved registers spilled: s0..s11 = 12 */
#define RISCV_NCALLEE 12

#ifndef __ASSEMBLER__
/* In C: RISCV_REGSZ is __riscv_xlen / 8 (8 or 4). */
#define RISCV_REG_SIZE RISCV_REGSZ
#else
/* In assembly: SZREG is the assembler-side equivalent (8 or 4). */
#define RISCV_REG_SIZE SZREG
#endif

/* Offsets within the trap frame (bytes from the low end of the frame).
 * mstatus and mepc sit at the bottom (lowest addresses).  Each slot is
 * one RISCV_REG_SIZE, so the offsets scale with XLEN. */
#define RISCV_TF_MSTATUS (0 * RISCV_REG_SIZE)
#define RISCV_TF_MEPC    (1 * RISCV_REG_SIZE)
#define RISCV_TF_S0      (2 * RISCV_REG_SIZE)
#define RISCV_TF_S1      (3 * RISCV_REG_SIZE)
#define RISCV_TF_S2      (4 * RISCV_REG_SIZE)
#define RISCV_TF_S3      (5 * RISCV_REG_SIZE)
#define RISCV_TF_S4      (6 * RISCV_REG_SIZE)
#define RISCV_TF_S5      (7 * RISCV_REG_SIZE)
#define RISCV_TF_S6      (8 * RISCV_REG_SIZE)
#define RISCV_TF_S7      (9 * RISCV_REG_SIZE)
#define RISCV_TF_S8      (10 * RISCV_REG_SIZE)
#define RISCV_TF_S9      (11 * RISCV_REG_SIZE)
#define RISCV_TF_S10     (12 * RISCV_REG_SIZE)
#define RISCV_TF_S11     (13 * RISCV_REG_SIZE)
#define RISCV_TF_RA      (14 * RISCV_REG_SIZE)
#define RISCV_TF_T0      (15 * RISCV_REG_SIZE)
#define RISCV_TF_T1      (16 * RISCV_REG_SIZE)
#define RISCV_TF_T2      (17 * RISCV_REG_SIZE)
#define RISCV_TF_T3      (18 * RISCV_REG_SIZE)
#define RISCV_TF_T4      (19 * RISCV_REG_SIZE)
#define RISCV_TF_T5      (20 * RISCV_REG_SIZE)
#define RISCV_TF_T6      (21 * RISCV_REG_SIZE)
#define RISCV_TF_A0      (22 * RISCV_REG_SIZE)
#define RISCV_TF_A1      (23 * RISCV_REG_SIZE)
#define RISCV_TF_A2      (24 * RISCV_REG_SIZE)
#define RISCV_TF_A3      (25 * RISCV_REG_SIZE)
#define RISCV_TF_A4      (26 * RISCV_REG_SIZE)
#define RISCV_TF_A5      (27 * RISCV_REG_SIZE)
#define RISCV_TF_A6      (28 * RISCV_REG_SIZE)
#define RISCV_TF_A7      (29 * RISCV_REG_SIZE)

/* Total trap frame size: 2 (mstatus+mepc) + 12 callee + 16 caller = 30 regs */
#define RISCV_TF_SIZE (30 * RISCV_REG_SIZE)

/* Byte offset of the sp field within struct eas_thread, used by the
 * assembly trap handler to load/store the saved stack pointer.
 * sp is the first member so the offset is 0 on both RV32 and RV64. */
#define EAS_THREAD_SP_OFFSET 0

#ifndef __ASSEMBLER__

_Static_assert(offsetof(struct eas_thread, sp) < sizeof(struct eas_thread),
	       "struct eas_thread missing sp field");

_Static_assert(offsetof(struct eas_thread, sp) == EAS_THREAD_SP_OFFSET,
	       "eas_thread.sp offset mismatch -- update EAS_THREAD_SP_OFFSET in riscv_context.h");

/**
 * @brief Entry trampoline called by the first context restore.
 *
 * The initial frame's @c mepc points here; @c s0 carries the entry
 * function pointer and @c s1 carries the user argument.  Forwards to
 * the real entry and loops forever if it returns.
 */
void riscv_thread_entry_trampoline(void);

#endif /* __ASSEMBLER__ */

#endif /* RISCV_CONTEXT_H */
