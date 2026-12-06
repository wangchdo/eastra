/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_SYS_PRINTK_H
#define EAS_SYS_PRINTK_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Kernel formatted output (printf subset).
 *
 * Supported conversions: d/i, u, x, X, o, c, s, p, %%, and -- with
 * CONFIG_PRINTK_FLOAT (the default) -- f/F, e/E, g/G.  Without it a
 * float conversion is printed verbatim and its argument is not
 * consumed.
 * Length modifiers: l, ll, h, hh, z, j, t (L accepted as l for floats).
 * Flags: '-' (left align), '0' (zero pad), '+' (force sign),
 *        ' ' (space for positive), '#' (alternate form).
 * Field width and precision (.N) are supported.
 * Floating point uses an internal dependency-free formatter (no libm);
 * %Lf (long double) is accepted but processed as double.
 * inf/nan are rendered as "inf"/"nan" (or "INF"/"NAN" with uppercase
 * conversions).
 *
 * @param format  printf-style format string (may be NULL, no-op).
 */
void printk(const char *format, ...);

/**
 * @brief va_list variant of printk().
 *
 * @param format  printf-style format string (may be NULL, no-op).
 * @param args    Variadic argument list.
 */
void vprintk(const char *format, va_list args);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SYS_PRINTK_H */
