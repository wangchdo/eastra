/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief String operations (strlen/strcpy/strncpy/strcmp/strncmp/
 *        strchr/strrchr/strcat/strncat)
 *
 * Byte-at-a-time implementations; strings are short in kernel context
 * so word-width optimization is not worth the complexity here.
 */

#include <eas/config.h>
#include <eas/compiler.h>
#include <string.h>

eas_no_builtin("strlen") size_t strlen(const char *s)
{
	size_t n = 0;
	while (*s++ != '\0')
		n++;
	return n;
}

eas_no_builtin("strcpy") char *strcpy(char *eas_restrict dst, const char *eas_restrict src)
{
	char *d = dst;
	while ((*d++ = *src++) != '\0')
		;
	return dst;
}

eas_no_builtin("strncpy") char *strncpy(char *eas_restrict dst, const char *eas_restrict src,
					size_t n)
{
	char *d = dst;
	while (n != 0 && *src != '\0') {
		*d++ = *src++;
		n--;
	}
	while (n != 0) {
		*d++ = '\0';
		n--;
	}
	return dst;
}

eas_no_builtin("strcmp") int strcmp(const char *s1, const char *s2)
{
	while (*s1 != '\0' && *s1 == *s2) {
		s1++;
		s2++;
	}
	return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

eas_no_builtin("strncmp") int strncmp(const char *s1, const char *s2, size_t n)
{
	while (n != 0 && *s1 != '\0' && *s1 == *s2) {
		s1++;
		s2++;
		n--;
	}
	if (n == 0)
		return 0;
	return (int)(unsigned char)*s1 - (int)(unsigned char)*s2;
}

eas_no_builtin("strchr") char *strchr(const char *s, int c)
{
	char ch = (char)c;
	for (;; s++) {
		if (*s == ch)
			return (char *)s;
		if (*s == '\0')
			return NULL;
	}
}

eas_no_builtin("strrchr") char *strrchr(const char *s, int c)
{
	char ch = (char)c;
	const char *match = NULL;
	for (;;) {
		if (*s == ch)
			match = s;
		if (*s == '\0')
			break;
		s++;
	}
	return (char *)match;
}

eas_no_builtin("strcat") char *strcat(char *eas_restrict dst, const char *eas_restrict src)
{
	char *d = dst + strlen(dst);
	while ((*d++ = *src++) != '\0')
		;
	return dst;
}

eas_no_builtin("strncat") char *strncat(char *eas_restrict dst, const char *eas_restrict src,
					size_t n)
{
	char *d = dst + strlen(dst);
	while (n != 0 && *src != '\0') {
		*d++ = *src++;
		n--;
	}
	*d = '\0';
	return dst;
}
