/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARMv7-M syscall entry stubs
 *
 * arch_syscall_yield() and arch_syscall_start() are the thread-side
 * wrappers that trap into the exception handler via @c svc #0.  The
 * actual context switch (register save/restore, sp switch) happens
 * inside the PendSV handler on exception exit, not here.
 *
 * ABI: r3 holds the syscall number (see <eas/syscall.h>); r0 holds
 * the sole argument for arch_syscall_start().  Both are part of the
 * hardware-stacked basic frame, which is how the C-side dispatcher
 * in trap.c reads them back -- so they must sit in those registers
 * at the @c svc instruction, which the register-bound asm operands
 * guarantee.
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/syscall.h>

void arch_syscall_yield(void)
{
	register unsigned long r3 __asm__("r3") = EAS_SYS_YIELD;

	/* Unmask before trapping.  Kernel critical sections mask via
	 * BASEPRI (arch_kernel_irq_lock), which never blocks SVC
	 * (priority 0, above the kernel threshold -- see cortexm.h),
	 * so callers may arrive inside a kernel lock and the svc
	 * still traps immediately.  The cpsie only covers PRIMASK,
	 * in case the caller holds a hard arch_irq_lock() or board
	 * early code left it set; the deferred PendSV switch is
	 * unblocked separately in cortexm_exit_tail.  The cpsie and
	 * the svc share one asm block so nothing can slip between
	 * them. */
	__asm__ volatile("cpsie i\n"
			 "svc #0"
			 :
			 : "r"(r3)
			 : "memory");
}

void arch_syscall_start(struct eas_thread *thread)
{
	register unsigned long r0 __asm__("r0") = (unsigned long)thread;
	register unsigned long r3 __asm__("r3") = EAS_SYS_START;

	/* Never returns: PendSV discards the boot frames and switches
	 * into the first thread, so any epilogue here is dead code. */
	__asm__ volatile("svc #0" : : "r"(r0), "r"(r3) : "memory");
}
