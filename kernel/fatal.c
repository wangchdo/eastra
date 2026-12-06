/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel fatal-error path: eas_panic() and failed EAS_ASSERT()s
 *
 * Report, board hook, stop.  On a target the report goes through
 * printk() and the system halts with every interrupt masked; in the
 * host unit tests it goes to stderr and the process aborts, so a
 * failed assertion ends the test with a non-zero exit like any other
 * program.
 *
 * The target build is the only one that links printk(): eas_kernel is
 * compiled with EAS_TARGET there (see kernel/CMakeLists.txt).
 */

#include <eas/config.h>
#include <eas/fatal.h>

#include <stdarg.h>

#ifdef EAS_TARGET
#include <eas/arch.h>
#include <eas/sys/printk.h>

static void fatal_print(const char *s)
{
	/* printk() takes the console lock only outside ISRs, so this is
	 * also safe from the tick that caught an overflowing stack. */
	printk("%s", s);
}

static void fatal_vprint(const char *fmt, va_list args)
{
	vprintk(fmt, args);
}

#else /* host unit tests */

#include <stdio.h>

/* The host tests put the built-in libc's headers ahead of the
 * system's, and its <stdlib.h> declares no abort(): the host's is
 * named here instead. */
_Noreturn void abort(void);

static void fatal_print(const char *s)
{
	fputs(s, stderr);
}

static void fatal_vprint(const char *fmt, va_list args)
{
	vfprintf(stderr, fmt, args);
}

#endif /* EAS_TARGET */

/* Nothing in the tree defines this: it exists so that a board can. */
__attribute__((weak)) void eas_panic_hook(void)
{}

void eas_assert_failed(const char *expr, const char *file, int line)
{
	eas_panic("assertion failed: %s at %s:%d", expr, file, line);
}

void eas_panic(const char *format, ...)
{
	va_list args;

	fatal_print("panic: ");
	va_start(args, format);
	fatal_vprint(format, args);
	va_end(args);
	fatal_print("\n");

#ifdef EAS_TARGET
	/* From here on no interrupt may run: one could touch what is
	 * left of the state that got us here, or switch onto a stack
	 * that no longer exists.  The hook runs under the mask. */
	arch_irq_lock();
	eas_panic_hook();
	for (;;) {
		arch_cpu_idle();
	}
#else
	eas_panic_hook();
	abort();
#endif
}
