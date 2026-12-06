/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Default-heap allocation front-end
 *
 * Implements the @c eas_malloc family declared in <eas/mm.h>.  Each
 * entry point resolves the current default heap, takes a flat IRQ
 * critical section, and forwards to the corresponding @c eas_heap_*
 * primitive.  See the header for the threading/ISR contract.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#include <eas/arch.h>
#include <eas/heap.h>
#include <eas/kernel.h>
#include <eas/mm.h>

static struct eas_heap g_default_heap;
static bool g_default_ready;

int eas_malloc_init(void *start, size_t size)
{
	int ret = eas_heap_init(&g_default_heap);
	if (ret != 0)
		return ret;

	ret = eas_heap_add_region(&g_default_heap, start, size);
	if (ret != 0)
		return ret;

	g_default_ready = true;
	return 0;
}

void *eas_malloc(size_t bytes)
{
	if (!g_default_ready)
		return NULL;

	unsigned int key = eas_enter_critical();
	void *p = eas_heap_malloc(&g_default_heap, bytes);
	eas_exit_critical(key);
	return p;
}

void *eas_aligned_alloc(size_t align, size_t bytes)
{
	if (!g_default_ready)
		return NULL;

	unsigned int key = eas_enter_critical();
	void *p = eas_heap_aligned_alloc(&g_default_heap, align, bytes);
	eas_exit_critical(key);
	return p;
}

void *eas_calloc(size_t n, size_t size)
{
	if (!g_default_ready || n == 0 || size == 0)
		return NULL;
	if (n > (size_t)-1 / size)
		return NULL;

	size_t bytes = n * size;

	unsigned int key = eas_enter_critical();
	void *p = eas_heap_malloc(&g_default_heap, bytes);
	eas_exit_critical(key);

	if (p != NULL)
		memset(p, 0, bytes);
	return p;
}

void *eas_realloc(void *ptr, size_t bytes)
{
	if (!g_default_ready)
		return NULL;

	/* Trivial edges: malloc and free already handle their own
	 * locking. */
	if (ptr == NULL)
		return eas_malloc(bytes);
	if (bytes == 0) {
		eas_free(ptr);
		return NULL;
	}

	unsigned int key;
	bool inplace;

	/* Validate first: an invalid pointer must fail exactly like
	 * eas_heap_realloc() would (and never feed the memcpy below). */
	key = eas_enter_critical();
	size_t old_usable = eas_heap_usable_size(&g_default_heap, ptr);
	eas_exit_critical(key);
	if (old_usable == 0)
		return NULL;

	/* Grow by absorbing the neighbour (or shrink): no copy, all
	 * inside the critical section. */
	key = eas_enter_critical();
	inplace = eas_heap_resize_inplace(&g_default_heap, ptr, bytes);
	eas_exit_critical(key);
	if (inplace)
		return ptr;

	/* Must move: allocate under the lock, run the copy with
	 * interrupts RESTORED -- a large block's memcpy inside the
	 * critical section would inflate every IRQ's latency -- then
	 * return the old block under the lock.  The blocks are
	 * caller-owned between the sections, so nothing can touch
	 * them; only the heap's free lists need the lock. */
	key = eas_enter_critical();
	void *p = eas_heap_malloc(&g_default_heap, bytes);
	eas_exit_critical(key);
	if (p == NULL)
		return NULL;

	size_t copy = (bytes < old_usable) ? bytes : old_usable;
	memcpy(p, ptr, copy);

	key = eas_enter_critical();
	eas_heap_free(&g_default_heap, ptr);
	eas_exit_critical(key);
	return p;
}

void eas_free(void *ptr)
{
	if (!g_default_ready || ptr == NULL)
		return;

	unsigned int key = eas_enter_critical();
	eas_heap_free(&g_default_heap, ptr);
	eas_exit_critical(key);
}

int eas_malloc_info(struct eas_heap_info *info)
{
	if (info == NULL || !g_default_ready)
		return -EINVAL;
	return eas_heap_info_get(&g_default_heap, info);
}

bool eas_malloc_validate(void)
{
	if (!g_default_ready)
		return false;
	return eas_heap_validate(&g_default_heap);
}
