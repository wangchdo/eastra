/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Default-heap allocation front-end
 *
 * The @c eas_heap_* family in <eas/heap.h> is a multi-instance,
 * caller-locked allocator: every call takes an explicit @c struct
 * eas_heap pointer and the caller serializes access.  That is the
 * right shape for subsystems that own a private pool (DMA buffers,
 * per-CPU caches, ...), but it is cumbersome for the common case of
 * "just give me some memory".
 *
 * This header provides the convenience layer on top: a single
 * process-wide default heap (owned by this module) plus an IRQ
 * lock/unlock critical section around every call, exposing the
 * familiar malloc/free semantics under a @c eas_ prefix.
 *
 * Threading contract
 * ------------------
 *   - Safe to call from any thread context.
 *   - @b Not callable from ISR context.  Heap mutation under a
 *     flat IRQ lock may exceed ISR latency budgets, and the lock is
 *     not re-entrant across the realloc fast path.  Callers in ISR
 *     context should use a pre-allocated ring or pool.
 *
 * Re-entrancy
 * -----------
 * @c eas_realloc() may internally call @c eas_heap_free() +
 * @c eas_heap_malloc(), and @c eas_heap_aligned_alloc() calls
 * @c eas_heap_malloc().  The @c eas_heap_* layer is lock-free by
 * contract, so a single outer IRQ mask in this wrapper covers the
 * whole call tree -- that is what makes the re-entrancy safe.  If a
 * real lock is ever introduced inside @c eas_heap_*, it must be
 * re-entrant or this wrapper must switch to an "already locked"
 * fast path to avoid deadlock.
 */

#ifndef EAS_MM_H
#define EAS_MM_H

#include <stddef.h>

#include <eas/heap.h>

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief One-shot default-heap setup.
 *
 * Initializes the module-owned heap descriptor, registers the
 * [@p start, @p start+@p size) region with it, and makes it the
 * default.  Must be called exactly once, before any @c eas_malloc
 * family call.
 *
 * @param start  Region start (will be aligned up).
 * @param size   Region size in bytes (will be aligned down).
 * @return 0 on success, negative errno on failure.
 */
int eas_malloc_init(void *start, size_t size);

/**
 * @brief Allocate @p bytes from the default heap.
 *
 * @param bytes  Number of bytes; 0 returns NULL.
 * @return Pointer aligned to @c EAS_HEAP_ALIGN, or NULL on failure.
 */
void *eas_malloc(size_t bytes);

/**
 * @brief Allocate aligned memory from the default heap.
 *
 * @param align  Alignment in bytes (power of 2, >= EAS_HEAP_ALIGN).
 *               0 is treated as EAS_HEAP_ALIGN.
 * @param bytes  Number of bytes.
 * @return Aligned pointer, or NULL on failure.
 */
void *eas_aligned_alloc(size_t align, size_t bytes);

/**
 * @brief Allocate zero-initialized memory.
 *
 * @param n     Number of elements.
 * @param size  Size of each element.
 * @return Zeroed pointer, or NULL on failure or overflow.
 */
void *eas_calloc(size_t n, size_t size);

/**
 * @brief Change the size of a previously allocated block.
 *
 * @param ptr   Pointer from a previous alloc, or NULL (acts as malloc).
 * @param bytes New size; 0 frees @p ptr and returns NULL.
 * @return New pointer (may differ from @p ptr), or NULL on failure.
 */
void *eas_realloc(void *ptr, size_t bytes);

/**
 * @brief Return memory to the default heap.
 *
 * @param ptr  Pointer from a previous alloc, or NULL (no-op).
 */
void eas_free(void *ptr);

/**
 * @brief Query statistics of the default heap.
 *
 * @param info  Output stats snapshot.
 * @return 0 on success, -EINVAL if @p info is NULL or no default heap.
 */
int eas_malloc_info(struct eas_heap_info *info);

/**
 * @brief Validate the default heap's chunk integrity.
 *
 * Walks every chunk in every region checking size/preceding/flag
 * consistency (requires CONFIG_HEAP_VALIDATE; otherwise always
 * returns true).
 *
 * @return true when the heap is consistent.
 */
bool eas_malloc_validate(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_MM_H */
