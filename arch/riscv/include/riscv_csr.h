/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V CSR access helpers
 *
 * Inline read/write helpers for the machine-mode CSRs the port needs:
 * mstatus, mie, mip, mhartid, mepc, mcause, mtval, mtvec, mscratch,
 * and the @c time CSR.  Each is a single CSR instruction.
 *
 * Assembly sources include this file for the macro forms only; C sources
 * get the @c static inline functions.
 */

#ifndef RISCV_CSR_H
#define RISCV_CSR_H

#ifndef __ASSEMBLER__
#include <stdint.h>

#define RISCV_CSR_READ(csr)                                               \
	({                                                                \
		unsigned long __v;                                        \
		__asm__ volatile("csrr %0, " #csr : "=r"(__v)::"memory"); \
		__v;                                                      \
	})

#define RISCV_CSR_WRITE(csr, val)                                            \
	do {                                                                 \
		unsigned long __v = (unsigned long)(val);                    \
		__asm__ volatile("csrw " #csr ", %0" ::"r"(__v) : "memory"); \
	} while (0)

#define RISCV_CSR_SET(csr, val)                                              \
	do {                                                                 \
		unsigned long __v = (unsigned long)(val);                    \
		__asm__ volatile("csrs " #csr ", %0" ::"r"(__v) : "memory"); \
	} while (0)

#define RISCV_CSR_CLEAR(csr, val)                                            \
	do {                                                                 \
		unsigned long __v = (unsigned long)(val);                    \
		__asm__ volatile("csrc " #csr ", %0" ::"r"(__v) : "memory"); \
	} while (0)

static inline unsigned long r_mstatus(void)
{
	return RISCV_CSR_READ(mstatus);
}
static inline void w_mstatus(unsigned long v)
{
	RISCV_CSR_WRITE(mstatus, v);
}

static inline unsigned long r_mie(void)
{
	return RISCV_CSR_READ(mie);
}
static inline void w_mie(unsigned long v)
{
	RISCV_CSR_WRITE(mie, v);
}

static inline unsigned long r_mip(void)
{
	return RISCV_CSR_READ(mip);
}

static inline unsigned long r_mhartid(void)
{
	return RISCV_CSR_READ(mhartid);
}

static inline unsigned long r_mepc(void)
{
	return RISCV_CSR_READ(mepc);
}
static inline void w_mepc(unsigned long v)
{
	RISCV_CSR_WRITE(mepc, v);
}

static inline unsigned long r_mcause(void)
{
	return RISCV_CSR_READ(mcause);
}
static inline unsigned long r_mtval(void)
{
	return RISCV_CSR_READ(mtval);
}

static inline void w_mtvec(unsigned long v)
{
	RISCV_CSR_WRITE(mtvec, v);
}

static inline void w_mscratch(unsigned long v)
{
	RISCV_CSR_WRITE(mscratch, v);
}

/* time CSR: free-running cycle counter, backed by CLINT mtime. */
static inline unsigned long r_time(void)
{
	return RISCV_CSR_READ(time);
}

/* sp / ra convenience (not CSRs but used alongside them). */
static inline unsigned long r_sp(void)
{
	unsigned long v;
	__asm__ volatile("mv %0, sp" : "=r"(v));
	return v;
}

#endif /* __ASSEMBLER__ */

#endif /* RISCV_CSR_H */
