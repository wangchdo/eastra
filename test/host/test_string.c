/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for lib/libc/string.  Our object files (mem.c/str.c)
 * are passed on the link line ahead of libc.a, so their definitions of
 * memset/memcpy/etc. override the host libc.  This lets us exercise the
 * BRT implementations through the standard prototypes in <string.h>.
 *
 *   gcc -Wall -Wextra -Werror -Iinclude -o test_string \
 *       test/test_string.c lib/libc/eas/source/string/mem.c \
 *       lib/libc/eas/source/string/str.c
 */

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <stdint.h>

static void test_memset(void)
{
	unsigned char buf[256];
	for (int i = 0; i < 256; i++)
		buf[i] = 0xAA;

	memset(buf, 0, 256);
	for (int i = 0; i < 256; i++)
		assert(buf[i] == 0);

	memset(buf, 0xFF, 128);
	for (int i = 0; i < 128; i++)
		assert(buf[i] == 0xFF);
	for (int i = 128; i < 256; i++)
		assert(buf[i] == 0);

	memset(buf + 1, 0x42, 7);
	assert(buf[0] == 0xFF);
	for (int i = 1; i < 8; i++)
		assert(buf[i] == 0x42);
	assert(buf[8] == 0xFF);

	printf("  memset OK\n");
}

static void test_memcpy(void)
{
	unsigned char src[300], dst[300];
	for (int i = 0; i < 300; i++)
		src[i] = (unsigned char)i;

	memcpy(dst, src, 300);
	for (int i = 0; i < 300; i++)
		assert(dst[i] == src[i]);

	memcpy(dst + 3, src + 1, 257);
	for (int i = 0; i < 257; i++)
		assert(dst[3 + i] == src[1 + i]);

	printf("  memcpy OK\n");
}

static void test_memmove(void)
{
	unsigned char buf[100];
	for (int i = 0; i < 100; i++)
		buf[i] = (unsigned char)i;

	/* Forward overlap: dst > src, must copy backwards. */
	memmove(buf + 10, buf, 50);
	for (int i = 0; i < 50; i++)
		assert(buf[10 + i] == (unsigned char)i);

	/* Backward overlap: dst < src. */
	for (int i = 0; i < 100; i++)
		buf[i] = (unsigned char)i;
	memmove(buf, buf + 10, 50);
	for (int i = 0; i < 50; i++)
		assert(buf[i] == (unsigned char)(i + 10));

	printf("  memmove OK\n");
}

static void test_memcmp(void)
{
	unsigned char a[] = {1, 2, 3, 4, 5};
	unsigned char b[] = {1, 2, 3, 4, 6};

	assert(memcmp(a, a, 5) == 0);
	assert(memcmp(a, b, 4) == 0);
	assert(memcmp(a, b, 5) < 0);
	assert(memcmp(b, a, 5) > 0);
	assert(memcmp(a, b, 0) == 0);

	printf("  memcmp OK\n");
}

static void test_memchr(void)
{
	const char *s = "hello world";
	assert(memchr(s, 'o', 11) == s + 4);
	assert(memchr(s, 'z', 11) == NULL);
	assert(memchr(s, 'h', 0) == NULL);
	assert(memchr(s, '\0', 12) == s + 11);

	printf("  memchr OK\n");
}

static void test_strlen(void)
{
	assert(strlen("") == 0);
	assert(strlen("a") == 1);
	assert(strlen("hello") == 5);
	printf("  strlen OK\n");
}

static void test_strcpy_strncpy(void)
{
	char buf[16];

	strcpy(buf, "hello");
	assert(strcmp(buf, "hello") == 0);

	strncpy(buf, "hi", 5);
	assert(buf[0] == 'h' && buf[1] == 'i' && buf[2] == '\0' && buf[3] == '\0' &&
	       buf[4] == '\0');

	strncpy(buf, "world", sizeof(buf));
	assert(buf[0] == 'w' && buf[1] == 'o' && buf[2] == 'r');

	printf("  strcpy/strncpy OK\n");
}

static void test_strcmp_strncmp(void)
{
	assert(strcmp("abc", "abc") == 0);
	assert(strcmp("abc", "abd") < 0);
	assert(strcmp("abd", "abc") > 0);
	assert(strcmp("ab", "abc") < 0);

	assert(strncmp("abcdef", "abcxyz", 3) == 0);
	assert(strncmp("abcdef", "abcxyz", 4) < 0);
	assert(strncmp("abc", "abc", 10) == 0);

	printf("  strcmp/strncmp OK\n");
}

static void test_strchr_strrchr(void)
{
	const char *s = "hello world";
	assert(strchr(s, 'o') == s + 4);
	assert(strchr(s, 'z') == NULL);
	assert(strchr(s, '\0') == s + 11);

	assert(strrchr(s, 'o') == s + 7);
	assert(strrchr(s, 'z') == NULL);
	assert(strrchr(s, 'h') == s);

	printf("  strchr/strrchr OK\n");
}

static void test_strcat_strncat(void)
{
	char buf[32] = "hello";
	strcat(buf, " world");
	assert(strcmp(buf, "hello world") == 0);

	char buf2[8] = "a";
	strncat(buf2, "bcdef", 3);
	assert(strcmp(buf2, "abcd") == 0);

	printf("  strcat/strncat OK\n");
}

int main(void)
{
	test_memset();
	test_memcpy();
	test_memmove();
	test_memcmp();
	test_memchr();
	test_strlen();
	test_strcpy_strncpy();
	test_strcmp_strncmp();
	test_strchr_strrchr();
	test_strcat_strncat();

	printf("\nAll string tests passed.\n");
	return 0;
}
