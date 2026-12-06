/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Compiler attributes
 *
 * Provides attributes that are needed across the codebase but are not
 * part of standard C.  Kept separate so low-level code (libc, mm) can
 * include it without pulling in kernel headers.
 */

#ifndef EAS_COMPILER_H
#define EAS_COMPILER_H

#include <eas/config.h>

/**
 * @def EAS_EXT_RAM
 *
 * "This buffer is a good tenant for external SRAM."  On boards whose
 * linker script provides the @c .ext_ram window (CONFIG_EXT_RAM_SECTION,
 * selected by the driver that maps it) the variable lands there --
 * freeing internal RAM; on every other board the macro expands to
 * nothing and the variable is ordinary @c .bss, so the source stays
 * portable across boards with no placement ifdeffery.
 *
 * Contract: the variable must tolerate NOLOAD semantics -- either it
 * is written before it is ever read, or its owner explicitly clears
 * it once the window is up (the FSMC bank comes alive at
 * dt_init_early, i.e. before any EAS_SYS_INIT level runs).  CPU-only
 * data only: no NIC/DMA engine may master transfers to it.
 */
#ifdef CONFIG_EXT_RAM_SECTION
#define EAS_EXT_RAM __attribute__((used, aligned(4), section(".ext_ram")))
#else
#define EAS_EXT_RAM __attribute__((used, aligned(4)))
#endif

/**
 * @def eas_no_builtin(fn)
 *
 * Prevent GCC from recognizing loop patterns inside a function and
 * rewriting them as calls to @p fn (e.g. a byte-fill loop turning into
 * a self-referential memset call, causing infinite recursion).
 *
 * This attribute must be applied to every libc function that implements
 * a compiler-known builtin (memset, memcpy, memmove, memcmp, strlen...).
 *
 * On clang we use the finer-grained @c no_builtin("fn").  On GCC < 4.6
 * the attribute is unavailable; we fall back to a file-scope pragma by
 * disabling tree-loop-distribute-patterns for the whole TU, applied via
 * the @c -ffreestanding flag in the build system instead.
 */
#if defined(__clang__)
#define eas_no_builtin(fn) __attribute__((no_builtin(fn)))
#elif defined(__GNUC__) && ((__GNUC__ > 4) || (__GNUC__ == 4 && __GNUC_MINOR__ >= 6))
#define eas_no_builtin(fn) __attribute__((__optimize__("-fno-tree-loop-distribute-patterns")))
#else
#define eas_no_builtin(fn)
#endif

/**
 * @def eas_noreturn
 *
 * The function never returns, so the compiler need not keep anything
 * alive after a call to it.  On the fatal path (<eas/fatal.h>) this is
 * what lets a caller follow eas_panic() with nothing at all.
 */
#if defined(__GNUC__) || defined(__clang__)
#define eas_noreturn __attribute__((noreturn))
#else
#define eas_noreturn
#endif

/**
 * @def eas_printf_like(f, v)
 *
 * Check a printf-style function's format string and arguments the way
 * the compiler checks printf() itself (-Wformat): @p f is the index of
 * the format parameter, @p v the index of the first parameter the
 * conversions consume (the "..." itself, counting from 1).
 */
#if defined(__GNUC__) || defined(__clang__)
#define eas_printf_like(f, v) __attribute__((format(printf, f, v)))
#else
#define eas_printf_like(f, v)
#endif

/**
 * @def eas_restrict
 *
 * C99 @c restrict keyword, portably spelled.  Used in string function
 * prototypes to match <string.h> semantics.
 */
#if defined(__STDC_VERSION__) && __STDC_VERSION__ >= 199901L
#define eas_restrict restrict
#elif defined(__GNUC__)
#define eas_restrict __restrict__
#else
#define eas_restrict
#endif

/**
 * @def eas_align_mask(a)
 *
 * Bitmask for alignment @p a (a power of two): @c a == 8 yields 0x7.
 * Used as the operand to @c & ~eas_align_mask(a) or @c + eas_align_mask(a).
 */
#define eas_align_mask(a) ((size_t)(a) - 1U)

/**
 * @def eas_align_up(v, a)
 *
 * Round @p v up to the next multiple of @p a (a power of two).
 */
#define eas_align_up(v, a) (((v) + eas_align_mask(a)) & ~eas_align_mask(a))

/**
 * @def eas_align_up_ptr(p, a)
 *
 * Round pointer @p p up to the next @p a-byte boundary (a power of two).
 */
#define eas_align_up_ptr(p, a) ((void *)eas_align_up((uintptr_t)(p), (a)))

#endif /* EAS_COMPILER_H */
