/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_LIBC_STDLIB_H
#define EAS_LIBC_STDLIB_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Absolute value of @p j. */
int abs(int j);

/** Absolute value of @p j (long). */
long labs(long j);

#ifdef __cplusplus
}
#endif

#endif /* EAS_LIBC_STDLIB_H */
