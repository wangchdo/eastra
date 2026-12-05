/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for eas_heap: lib/heap/heap.c over the TLSF engine.
 * The CMakeLists links both with the log stand-in (log_stub.c); by
 * hand:
 *   gcc -Wall -Wextra -Werror -Iinclude -I<build>/include -o test_heap \
 *       test/host/test_heap.c lib/heap/heap.c lib/heap/tlsf.c \
 *       test/host/log_stub.c
 */

#include <stdio.h>
#include <string.h>
#include <assert.h>
#include <eas/heap.h>

/* 64 KB heap backed by a static array, 8-byte aligned. */
static unsigned char heap_buf[64 * 1024] __attribute__((aligned(16)));
static struct eas_heap heap;

static void test_basic_alloc_free(void)
{
	printf("== test_basic_alloc_free ==\n");
	int rc = eas_heap_init(&heap);
	assert(rc == 0);
	rc = eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));
	assert(rc == 0);

	void *p = eas_heap_malloc(&heap, 100);
	assert(p != NULL);
	assert(((uintptr_t)p % 16) == 0);

	struct eas_heap_info info;
	eas_heap_info_get(&heap, &info);
	printf("  after malloc(100): used=%zu nalloc=%zu\n", info.used, info.nalloc);
#if CONFIG_HEAP_STATS
	assert(info.nalloc == 1);
#endif

	memset(p, 0xAB, 100); /* should not crash */

	eas_heap_free(&heap, p);

	eas_heap_info_get(&heap, &info);
	printf("  after free:        used=%zu nalloc=%zu\n", info.used, info.nalloc);
#if CONFIG_HEAP_STATS
	assert(info.nalloc == 0);
	assert(info.used == 0);
#endif

	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

static void test_reuse_after_free(void)
{
	printf("== test_reuse_after_free ==\n");
	eas_heap_init(&heap);
	eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));

	void *p1 = eas_heap_malloc(&heap, 100);
	eas_heap_free(&heap, p1);
	void *p2 = eas_heap_malloc(&heap, 100);
	/* After free + malloc of the same size, we should reuse the chunk. */
	assert(p2 != NULL);
	/* p2 may or may not equal p1 depending on bucket reordering, but
	 * the heap should remain consistent. */
	eas_heap_free(&heap, p2);

	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

static void test_coalesce(void)
{
	printf("== test_coalesce ==\n");
	eas_heap_init(&heap);
	eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));

	/* Allocate three contiguous chunks. */
	void *a = eas_heap_malloc(&heap, 200);
	void *b = eas_heap_malloc(&heap, 200);
	void *c = eas_heap_malloc(&heap, 200);
	assert(a && b && c);

	struct eas_heap_info info1;
	eas_heap_info_get(&heap, &info1);

	/* Free middle then outer two: full coalescing should leave the heap
	 * with exactly one free chunk (plus the tail sentinel). */
	eas_heap_free(&heap, b);
	eas_heap_free(&heap, a);
	eas_heap_free(&heap, c);

	struct eas_heap_info info2;
	eas_heap_info_get(&heap, &info2);
	printf("  used=%zu (expect 0), nfree=%zu (expect 1)\n", info2.used, info2.nfree);
#if CONFIG_HEAP_STATS
	assert(info2.used == 0);
#endif
	assert(info2.nfree == 1); /* everything coalesced into one free chunk */

	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

static void test_calloc(void)
{
	printf("== test_calloc ==\n");
	eas_heap_init(&heap);
	eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));

	int *arr = eas_heap_calloc(&heap, 50, sizeof(int));
	assert(arr != NULL);
	for (int i = 0; i < 50; i++)
		assert(arr[i] == 0);

	eas_heap_free(&heap, arr);
	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

static void test_exhaustion(void)
{
	printf("== test_exhaustion ==\n");
	eas_heap_init(&heap);
	eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));

	/* Allocate until failure. */
	int n = 0;
	void *ptrs[1000];
	for (; n < 1000; n++) {
		ptrs[n] = eas_heap_malloc(&heap, 256);
		if (ptrs[n] == NULL)
			break;
	}
	printf("  allocated %d x 256B before exhaustion\n", n);
	assert(n > 0 && n < 1000);

	/* Free everything; heap should return to a clean state. */
	for (int i = 0; i < n; i++)
		eas_heap_free(&heap, ptrs[i]);

	struct eas_heap_info info;
	eas_heap_info_get(&heap, &info);
#if CONFIG_HEAP_STATS
	assert(info.used == 0);
#endif
	assert(info.nfree == 1);
	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

static void test_realloc(void)
{
	printf("== test_realloc ==\n");
	eas_heap_init(&heap);
	eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));

	char *p = eas_heap_malloc(&heap, 100);
	assert(p != NULL);
	memset(p, 'A', 100);

	/* Grow. */
	char *q = eas_heap_realloc(&heap, p, 500);
	assert(q != NULL);
	for (int i = 0; i < 100; i++)
		assert(q[i] == 'A');

	/* Shrink. */
	char *r = eas_heap_realloc(&heap, q, 50);
	assert(r != NULL);

	eas_heap_free(&heap, r);
	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

static void test_realloc_grow_inplace(void)
{
	printf("== test_realloc_grow_inplace ==\n");
	eas_heap_init(&heap);
	eas_heap_add_region(&heap, heap_buf, sizeof(heap_buf));

	/* A small allocation at the front, then a growing realloc
	 * series (the LVGL style-array pattern).  The in-place grow
	 * path absorbs the following free chunk -- the surplus must
	 * be split back, or one small realloc swallows the whole
	 * free space and starves later allocations (regression). */
	char *p = eas_heap_realloc(&heap, NULL, 5);
	assert(p != NULL);
	memset(p, 'A', 5);

	for (size_t n = 10; n <= 100; n += 5) {
		char *q = eas_heap_realloc(&heap, p, n);

		assert(q != NULL);
		for (size_t i = 0; i < 5; i++)
			assert(q[i] == 'A');
		p = q;
	}

	void *other = eas_heap_malloc(&heap, 1024);

	assert(other != NULL);

	struct eas_heap_info info;

	eas_heap_info_get(&heap, &info);
#if CONFIG_HEAP_STATS
	assert(info.used < 32 * 1024);
#endif

	eas_heap_free(&heap, p);
	eas_heap_free(&heap, other);
	eas_heap_info_get(&heap, &info);
#if CONFIG_HEAP_STATS
	assert(info.used == 0);
#endif
	assert(eas_heap_validate(&heap));
	printf("  OK\n");
}

int main(void)
{
	test_basic_alloc_free();
	test_reuse_after_free();
	test_coalesce();
	test_calloc();
	test_exhaustion();
	test_realloc();
	test_realloc_grow_inplace();

	printf("\nAll heap tests passed.\n");
	return 0;
}
