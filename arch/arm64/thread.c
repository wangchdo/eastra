/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 thread stack initialization
 *
 * Builds the initial exception frame for a new thread so that the
 * first context restore lands in the entry trampoline.
 *
 * The initial frame matches the regular exception frame layout (see
 * arm64_context.h): x0..x30, elr_el1, spsr_el1 -- and, with
 * ARM64_FP_SUPPORT, the FP/SIMD state, zeroed like the rest: an fpcr
 * of 0 rounds to nearest and traps nothing.  Only elr, x0 and
 * x19 carry meaningful values; everything else is zeroed for
 * debuggability.
 */

#include <eas/config.h>
#include <eas/thread.h>
#include <eas/arch.h>
#include "arm64_context.h"
#include "sysreg.h"

typedef unsigned long reg_t;

/**
 * @brief Entry trampoline reached by the first context restore.
 *
 * x19 carries the entry function pointer and x0 the user argument
 * (both restored from the frame).  Forwards to the real entry; when
 * it returns the thread terminates itself via eas_thread_exit(),
 * which switches away -- the wfi loop below is only a defensive
 * backstop.  (Not naked: the compiler frame sits on the ISR stack
 * and is never unwound.)
 */
void arm64_thread_entry_trampoline(void)
{
	/* The clobber list is deliberately minimal: the asm is the whole
	 * function body (no live C state around it) and control never
	 * falls back into C -- eas_thread_exit() switches away and the
	 * wfi loop is only a backstop.  x0/x30 are clobbered right in
	 * the instruction stream, and "memory" keeps the compiler from
	 * caching anything across the (never-taken) return path. */
	__asm__ volatile("blr    x19            \n"
			 "mov    x0, xzr        \n"  /* retval = NULL */
			 "bl     eas_thread_exit\n"  /* never returns */
			 "1:  wfi                \n" /* backstop only */
			 "    b    1b            \n"
			 :
			 :
			 : "x0", "x30", "memory");
}

void arch_stack_init(struct eas_thread *thread, void (*entry)(void *arg), void *arg)
{
	reg_t *sp = (reg_t *)((char *)thread->stack_base + thread->stack_size);

	/* 16-byte stack alignment per the AArch64 ABI. */
	sp = (reg_t *)((uintptr_t)sp & ~(uintptr_t)0xF);

	sp -= ARM64_TF_SIZE / sizeof(reg_t);

	for (unsigned int i = 0; i < ARM64_TF_SIZE / sizeof(reg_t); i++)
		sp[i] = 0;

	/* elr -> trampoline; spsr -> EL1h, interrupts enabled on eret. */
	sp[ARM64_TF_ELR / sizeof(reg_t)] = (reg_t)(void *)arm64_thread_entry_trampoline;
	sp[ARM64_TF_SPSR / sizeof(reg_t)] = ARM64_SPSR_EL1H;

	/* x0 = user argument; x19 = entry function. */
	sp[ARM64_TF_X0 / sizeof(reg_t)] = (reg_t)(void *)arg;
	sp[19] = (reg_t)(void *)entry;

	eas_thread_sp_set(thread, sp);
}
