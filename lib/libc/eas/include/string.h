/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Minimal freestanding <string.h>
 *
 * Declares the string/mem functions implemented in
 * lib/libc/eas/source/string/.  Matches the C99 freestanding subset:
 * the compiler is allowed to emit calls to memset/memcpy/memmove/
 * memcmp/memchr at any time, so these prototypes must always be visible.
 */

#ifndef EAS_LIBC_STRING_H
#define EAS_LIBC_STRING_H

#include <stddef.h>
#include <eas/compiler.h>

#ifdef __cplusplus
extern "C" {
#endif

void *memset(void *s, int c, size_t n);
void *memcpy(void *eas_restrict dst, const void *eas_restrict src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
int memcmp(const void *s1, const void *s2, size_t n);
void *memchr(const void *s, int c, size_t n);

size_t strlen(const char *s);
char *strcpy(char *eas_restrict dst, const char *eas_restrict src);
char *strncpy(char *eas_restrict dst, const char *eas_restrict src, size_t n);
int strcmp(const char *s1, const char *s2);
int strncmp(const char *s1, const char *s2, size_t n);
char *strchr(const char *s, int c);
char *strrchr(const char *s, int c);
char *strcat(char *eas_restrict dst, const char *eas_restrict src);
char *strncat(char *eas_restrict dst, const char *eas_restrict src, size_t n);

#ifdef __cplusplus
}
#endif

#endif /* EAS_LIBC_STRING_H */
