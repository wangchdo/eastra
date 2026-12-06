/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel assertions and fatal errors
 *
 * The one place the kernel reports a state it cannot recover from
 * and stops.  Two entry points:
 *
 *   - eas_panic(fmt, ...): from code that found the damage itself
 *     (a thread whose stack ran into its guard, an object in an
 *     impossible state).
 *   - EAS_ASSERT(cond): for a condition that must hold whenever the
 *     line is reached; a false one reports the expression and its
 *     source location.
 *
 * Both print through printk(), which also works from an ISR (it skips
 * the console lock there), then give the board its eas_panic_hook()
 * and stop with every interrupt masked -- the same last steps as
 * Zephyr's arch_system_halt() and NuttX's up_assert().  Neither
 * returns.
 *
 * eas_panic() relies on nothing but printk() and the arch interrupt
 * mask: not the scheduler, not the heap, no synchronization object.
 * It may run on the ISR stack of a tick, on a stack that already
 * overflowed, or before the kernel is up.
 *
 * A condition the caller can handle keeps its error return (NULL,
 * -EINVAL, false).  These are for bugs, and for damage that makes
 * going on unsafe.
 */

#ifndef EAS_FATAL_H
#define EAS_FATAL_H

#include <eas/compiler.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Report an unrecoverable error and stop the system.
 *
 * Prints "panic: " followed by the message, runs eas_panic_hook()
 * and halts with all interrupts masked.  Callable from thread or
 * ISR context, at any point after the console works.
 *
 * @param format  printf-style message (printk() subset).
 * @param ...     Arguments for @p format.
 */
void eas_panic(const char *format, ...) eas_printf_like(1, 2) eas_noreturn;

/**
 * @brief Board hook, run after a panic is reported and before the
 *        system stops.
 *
 * Weak and empty by default.  A board may make the stop visible (an
 * LED) or reset the SoC by providing its own; it runs with interrupts
 * masked and must not use kernel services.  The object or library
 * that defines it has to be linked into the image for the override to
 * take effect: with a plain archive the linker has no reason to pull
 * an object that only defines this function, and the weak default
 * wins silently.
 */
void eas_panic_hook(void);

/**
 * @brief Record a failed EAS_ASSERT() and stop the system.
 *
 * Not meant to be called directly; declared here because EAS_ASSERT()
 * expands in its callers.
 *
 * @param expr  Text of the asserted condition.
 * @param file  Source file of the assertion.
 * @param line  Line of the assertion.
 */
void eas_assert_failed(const char *expr, const char *file, int line) eas_noreturn;

/**
 * @brief Kernel assertion.
 *
 * With CONFIG_ASSERT the condition is checked; a false one reaches
 * eas_panic() with the expression, file and line.  Without it the
 * condition is not evaluated but still type-checked, so an assertion
 * never hides a broken build.
 *
 * @param cond  Condition that must be true.
 */
#ifdef CONFIG_ASSERT
#define EAS_ASSERT(cond)                                              \
	do {                                                          \
		if (!(cond))                                          \
			eas_assert_failed(#cond, __FILE__, __LINE__); \
	} while (0)
#else
#define EAS_ASSERT(cond)           \
	do {                       \
		if (0 && (cond)) { \
		}                  \
	} while (0)
#endif

#ifdef __cplusplus
}
#endif

#endif /* EAS_FATAL_H */
