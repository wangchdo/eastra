/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V syscall entry stubs
 *
 * arch_syscall_yield() and arch_syscall_start() are the user-side
 * wrappers that trap into the machine-mode trap handler via @c ecall.
 * The actual context switch (callee-saved register save/restore, sp
 * switch) is performed inside the trap handler, not here.
 *
 * ABI: a7 holds the syscall number (see <eas/syscall.h>); a0 holds the
 * sole argument for arch_syscall_start().
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/syscall.h>

void arch_syscall_yield(void)
{
	register unsigned long a7 __asm__("a7") = EAS_SYS_YIELD;
	__asm__ volatile("ecall" : : "r"(a7) : "memory");
}

void arch_syscall_start(struct eas_thread *thread)
{
	register unsigned long a0 __asm__("a0") = (unsigned long)thread;
	register unsigned long a7 __asm__("a7") = EAS_SYS_START;
	__asm__ volatile("ecall" : : "r"(a0), "r"(a7) : "memory");
}
