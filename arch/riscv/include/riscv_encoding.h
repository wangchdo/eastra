/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V CSR encoding and bit definitions
 *
 * Machine-mode register encodings used by the arch port: mstatus bits,
 * mie/mip bits, exception causes, and trap-related constants.  Values
 * follow the RISC-V privileged spec; the kernel runs in M-mode on this
 * port so the M-* encodings are the ones in active use.
 *
 * Width-dependent constants use the __riscv_xlen compiler builtin
 * (32 or 64), selected automatically from -march at compile time.  This
 * keeps a single source file valid for both RV32 and RV64.
 */

#ifndef RISCV_ENCODING_H
#define RISCV_ENCODING_H

#ifndef __ASSEMBLER__
#include <stdint.h>
#endif

/* ---- Register-width abstractions -------------------------------------- *
 * __riscv_xlen is a GCC/Clang builtin defined as the XLEN (32 or 64)
 * implied by -march.  The following macros let assembly and C code use
 * width-appropriate load/store mnemonics and sizes without #ifdef blocks.
 */

/* RISCV_XLEN is usable in both C and assembly preprocessor checks.
 * In C it evaluates to the __riscv_xlen builtin expression; in assembly
 * (cpp) it likewise works since cpp sees the builtin. */
#define RISCV_XLEN (__riscv_xlen)

#ifndef __ASSEMBLER__
/* In C: also expose the register size in bytes. */
#define RISCV_REGSZ (RISCV_XLEN / 8)
#endif

/* In assembly: REG_L/REG_S select ld/sd (RV64) or lw/sw (RV32).
 * SZREG is the register size in bytes (8 or 4) for stride arithmetic.
 * These mirror the Linux convention (arch/riscv/include/asm/asm.h). */
#if __riscv_xlen == 64
#define REG_L ld
#define REG_S sd
#define SZREG 8
#elif __riscv_xlen == 32
#define REG_L lw
#define REG_S sw
#define SZREG 4
#else
#error "Unsupported __riscv_xlen"
#endif

/* ---- mstatus bits --------------------------------------------------------*/

/* Machine-mode interrupt enable. */
#define MSTATUS_MIE (1UL << 3)
/* Previous machine interrupt enable (restored on mret). */
#define MSTATUS_MPIE (1UL << 7)
/* Previous privilege mode field. */
#define MSTATUS_MPP_MASK (3UL << 11)
#define MSTATUS_MPP_U    (0UL << 11)
#define MSTATUS_MPP_S    (1UL << 11)
#define MSTATUS_MPP_M    (3UL << 11)

/* Initial mstatus for a new thread: MPP=M (so mret keeps us in machine
 * mode) and MPIE=1 (so interrupts become enabled on first mret). */
#define RISCV_MSTATUS_INITIAL (MSTATUS_MPP_M | MSTATUS_MPIE)

/* ---- mie / mip bits ------------------------------------------------------*/

#define MIE_MSIE (1UL << 3)  /* machine software interrupt */
#define MIE_MTIE (1UL << 7)  /* machine timer interrupt */
#define MIE_MEIE (1UL << 11) /* machine external interrupt */

/* ---- mcause: exception codes --------------------------------------------*/

#define CAUSE_MISALIGNED_FETCH    0x0
#define CAUSE_FETCH_ACCESS        0x1
#define CAUSE_ILLEGAL_INSTRUCTION 0x2
#define CAUSE_BREAKPOINT          0x3
#define CAUSE_MISALIGNED_LOAD     0x4
#define CAUSE_LOAD_ACCESS         0x5
#define CAUSE_MISALIGNED_STORE    0x6
#define CAUSE_STORE_ACCESS        0x7
#define CAUSE_USER_ECALL          0x8
#define CAUSE_SUPERVISOR_ECALL    0xa
#define CAUSE_MACHINE_ECALL       0xb

/* mcause top bit distinguishes interrupts (1) from exceptions (0).
 * The bit position is XLEN-1 (bit 63 on RV64, bit 31 on RV32). */
#define MCAUSE_IRQ_BIT   (1UL << (RISCV_XLEN - 1))
#define MCAUSE_CODE_MASK (~MCAUSE_IRQ_BIT)

/* Machine interrupt cause codes (low bits of mcause when IRQ_BIT set). */
#define IRQ_M_SOFTWARE 3
#define IRQ_M_TIMER    7
#define IRQ_M_EXTERNAL 11

#endif /* RISCV_ENCODING_H */
