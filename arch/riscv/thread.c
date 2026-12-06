/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V thread stack initialization
 *
 * Builds the initial trap frame for a new thread so that the first
 * context switch (via the EAS_SYS_START / EAS_SYS_YIELD syscall) lands
 * in the entry trampoline, which in turn calls the real thread entry.
 *
 * The initial frame matches the regular trap frame layout (see
 * riscv_context.h): mstatus, mepc, s0-s11, ra, t0-t6, a0-a7.  Only
 * mepc, s0, and s1 carry meaningful values on the initial frame;
 * everything else is zeroed for debuggability.
 */

#include <eas/config.h>
#include <eas/thread.h>
#include <eas/arch.h>
#include "riscv_context.h"
#include "riscv_csr.h"
#include "riscv_encoding.h"

typedef unsigned long reg_t;

/**
 * @brief Entry trampoline reached by the first context restore.
 *
 * The initial frame's @c mepc points here; @c s0 carries the entry
 * function pointer and @c s1 carries the user argument (both restored
 * from the trap frame by the trap vector).  Forwards to the real
 * entry; when it returns the thread terminates itself via
 * eas_thread_exit() (which switches away, so the wfi loop below is
 * only a defensive backstop).
 *
 * Marked naked because we enter with a deliberately minimal register
 * state; the body is simple enough that no compiler-generated prologue
 * is wanted.
 */
__attribute__((naked)) void riscv_thread_entry_trampoline(void)
{
	__asm__ volatile("mv     a0, s1          \n" /* a0 = user arg (s1)            */
			 "jalr   s0              \n" /* call entry (s0)               */
			 "mv     a0, zero        \n" /* retval = NULL                 */
			 "call   eas_thread_exit \n" /* never returns                 */
			 "1:  wfi                \n" /* backstop only                 */
			 "    j    1b            \n");
}

void arch_stack_init(struct eas_thread *thread, void (*entry)(void *arg), void *arg)
{
	/* Top of the stack region (full-descending). */
	reg_t *sp = (reg_t *)((char *)thread->stack_base + thread->stack_size);

	/* 16-byte stack alignment per the RISC-V ABI (both ilp32 and lp64). */
	sp = (reg_t *)((uintptr_t)sp & ~(uintptr_t)0xF);

	/* Reserve the full trap frame. */
	sp -= RISCV_TF_SIZE / sizeof(reg_t);

	/* Zero-fill the frame for debuggability. */
	for (unsigned int i = 0; i < RISCV_TF_SIZE / sizeof(reg_t); i++)
		sp[i] = 0;

	/* mepc -> trampoline; mstatus -> MPP=M, MPIE=1 (irqs enabled). */
	sp[RISCV_TF_MEPC / sizeof(reg_t)] = (reg_t)(void *)riscv_thread_entry_trampoline;
	sp[RISCV_TF_MSTATUS / sizeof(reg_t)] = (reg_t)RISCV_MSTATUS_INITIAL;

	/* s0 = entry function, s1 = user argument. */
	sp[RISCV_TF_S0 / sizeof(reg_t)] = (reg_t)(void *)entry;
	sp[RISCV_TF_S1 / sizeof(reg_t)] = (reg_t)(void *)arg;

	eas_thread_sp_set(thread, sp);
}
