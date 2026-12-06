/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 syscall entry stubs
 *
 * arch_syscall_yield() and arch_syscall_start() are the user-side
 * wrappers that trap into the exception handler via @c SVC #0.  The
 * actual context switch (register save/restore, sp switch) happens
 * inside the exception exit path.
 *
 * ABI: x7 holds the syscall number (see <eas/syscall.h>); x0 holds
 * the argument for arch_syscall_start().
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/syscall.h>

void arch_syscall_yield(void)
{
	register unsigned long x7 __asm__("x7") = EAS_SYS_YIELD;
	__asm__ volatile("svc #0" : : "r"(x7) : "memory");
}

void arch_syscall_start(struct eas_thread *thread)
{
	register unsigned long x0 __asm__("x0") = (unsigned long)thread;
	register unsigned long x7 __asm__("x7") = EAS_SYS_START;
	__asm__ volatile("svc #0" : : "r"(x0), "r"(x7) : "memory");
}
