/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Memory block operations (memset/memcpy/memmove/memcmp/memchr)
 *
 * Word-width optimized implementation.  Uses @c uintptr_t as the native
 * word type, so it auto-adapts to 32-bit and 64-bit targets.  When
 * CONFIG_LIBC_ARCH_MEMOPS is enabled, the build system should
 * exclude this file and supply architecture-specific versions instead.
 *
 * Every function carries eas_no_builtin() to prevent GCC's loop pattern
 * recognition from rewriting the body as a call to itself.
 */

#include <eas/config.h>
#include <eas/compiler.h>
#include <string.h>
#include <stdint.h>

typedef uintptr_t eas_mem_word_t;

/* Use __INTPTR_WIDTH__ (predefined by GCC/Clang) so this works in #if. */
#define EAS_MEM_WORD_WIDTH __INTPTR_WIDTH__
#define EAS_MEM_WORD_BYTES (EAS_MEM_WORD_WIDTH / 8)
#define EAS_MEM_WORD_MASK  (EAS_MEM_WORD_BYTES - 1U)

#if EAS_MEM_WORD_WIDTH >= 32
#define EAS_MEM_WORD_HAS_32 1
#endif
#if EAS_MEM_WORD_WIDTH >= 64
#define EAS_MEM_WORD_HAS_64 1
#endif

eas_no_builtin("memset") void *memset(void *s, int c, size_t n)
{
	unsigned char *d = (unsigned char *)s;
	unsigned char byte = (unsigned char)c;

	/* Byte fill until word-aligned (or done). */
	while (n != 0 && ((uintptr_t)d & EAS_MEM_WORD_MASK) != 0) {
		*d++ = byte;
		n--;
	}

	/* Word fill as long as possible. */
	if (n >= EAS_MEM_WORD_BYTES) {
		eas_mem_word_t *dw = (eas_mem_word_t *)d;
		eas_mem_word_t wv = (eas_mem_word_t)byte;

		wv |= wv << 8;
#ifdef EAS_MEM_WORD_HAS_32
		wv |= wv << 16;
#endif
#ifdef EAS_MEM_WORD_HAS_64
		wv |= wv << 32;
#endif

		do {
			*dw++ = wv;
			n -= EAS_MEM_WORD_BYTES;
		} while (n >= EAS_MEM_WORD_BYTES);

		d = (unsigned char *)dw;
	}

	/* Trailing bytes. */
	while (n != 0) {
		*d++ = byte;
		n--;
	}

	return s;
}

eas_no_builtin("memcpy") void *memcpy(void *eas_restrict dst, const void *eas_restrict src,
				      size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;

	/* Use word copy only when source and destination have identical
	 * alignment; otherwise a word access could fault on strict-alignment
	 * architectures. */
	if ((((uintptr_t)d ^ (uintptr_t)s) & EAS_MEM_WORD_MASK) == 0) {
		/* Align the destination. */
		while (n != 0 && ((uintptr_t)d & EAS_MEM_WORD_MASK) != 0) {
			*d++ = *s++;
			n--;
		}

		/* Word copy. */
		if (n >= EAS_MEM_WORD_BYTES) {
			eas_mem_word_t *dw = (eas_mem_word_t *)d;
			const eas_mem_word_t *sw = (const eas_mem_word_t *)s;

			do {
				*dw++ = *sw++;
				n -= EAS_MEM_WORD_BYTES;
			} while (n >= EAS_MEM_WORD_BYTES);

			d = (unsigned char *)dw;
			s = (const unsigned char *)sw;
		}
	}

	/* Byte copy remainder. */
	while (n != 0) {
		*d++ = *s++;
		n--;
	}

	return dst;
}

eas_no_builtin("memmove") void *memmove(void *dst, const void *src, size_t n)
{
	unsigned char *d = (unsigned char *)dst;
	const unsigned char *s = (const unsigned char *)src;

	if (d == s || n == 0)
		return dst;

	if ((size_t)(d - s) < n) {
		/* Overlap with dst ahead of src: copy backwards. */
		while (n != 0) {
			n--;
			d[n] = s[n];
		}
	} else {
		/* No destructive overlap: forward copy. */
		while (n != 0) {
			*d++ = *s++;
			n--;
		}
	}

	return dst;
}

eas_no_builtin("memcmp") int memcmp(const void *s1, const void *s2, size_t n)
{
	const unsigned char *a = (const unsigned char *)s1;
	const unsigned char *b = (const unsigned char *)s2;

	while (n != 0) {
		if (*a != *b)
			return (int)*a - (int)*b;
		a++;
		b++;
		n--;
	}
	return 0;
}

eas_no_builtin("memchr") void *memchr(const void *s, int c, size_t n)
{
	const unsigned char *p = (const unsigned char *)s;
	unsigned char byte = (unsigned char)c;

	while (n != 0) {
		if (*p == byte)
			return (void *)p;
		p++;
		n--;
	}
	return NULL;
}
