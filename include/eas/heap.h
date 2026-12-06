/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Heap allocator public API
 *
 * BRT heap is a TLSF (Two-Level Segregated Fit) allocator:
 *   - Free blocks are indexed by a two-level bitmap over size
 *     classes, giving O(1) malloc/free with a bounded worst case.
 *   - Allocated/free state and previous-block-free hint are encoded
 *     in the low bits of the size field, so per-block metadata is
 *     two words plus a link stored in free blocks only.
 *   - Freed blocks are immediately merged with physically adjacent
 *     free neighbors.
 *   - Supports multiple non-contiguous regions per heap (pools
 *     sharing one control block).
 *
 * The implementation is not internally synchronized: every @c eas_heap_*
 * function is lock-free and re-entrant only by virtue of being called
 * from within a single critical section.  Callers that share a heap
 * across threads must serialize access themselves -- the convenience
 * layer in <eas/mm.h> (@c eas_malloc family) does this by wrapping
 * each call in a critical section.  Private
 * heaps used from a single context (a driver ISR-set, a test, ...) may
 * be called without any external lock.
 */

#ifndef EAS_MM_HEAP_H
#define EAS_MM_HEAP_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <eas/config.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Natural alignment of every allocation (2 * sizeof(void*)). */
#define EAS_HEAP_ALIGN (2U * sizeof(void *))

/** Maximum number of non-contiguous regions per heap (from Kconfig). */

/**
 * Opaque heap handle.
 *
 * The concrete allocator state (@c struct eas_heap_impl) is an internal
 * type defined only inside the implementation; it is allocated from the
 * first region registered with the heap and accessed solely through the
 * @c eas_heap_* API.  External code may store @c struct eas_heap by
 * value (it is a single pointer) and never needs its full layout.
 */
struct eas_heap {
	struct eas_heap_impl *impl; /**< Opaque allocator state. */
};

/** Heap statistics snapshot. */
struct eas_heap_info {
	size_t total;    /**< Total bytes managed by the heap. */
	size_t used;     /**< Current bytes allocated (incl. metadata). */
	size_t max_used; /**< Historical peak of `used`. */
	size_t free;     /**< Current free bytes. */
	size_t nalloc;   /**< Live allocation count. */
	size_t nfree;    /**< Free chunk count. */
};

/**
 * @brief Initialize a heap over one or more memory regions.
 *
 * The heap descriptor @p heap must already exist (static or dynamically
 * allocated).  Up to CONFIG_HEAP_MAX_REGIONS regions may be registered via
 * repeated calls to eas_heap_add_region(); this call finalizes setup.
 *
 * @param heap   Heap descriptor pointer.
 * @return 0 on success, negative errno on failure.
 */
int eas_heap_init(struct eas_heap *heap);

/**
 * @brief Register a memory region with a heap.
 *
 * Must be called after eas_heap_init() and before any allocation.
 * Regions may be non-contiguous; they are managed independently but
 * share the free-list buckets.
 *
 * @param heap  Heap descriptor pointer.
 * @param start Region start address (will be aligned up).
 * @param size  Region size in bytes (will be aligned down).
 * @return 0 on success, -ENOSPC if max regions exceeded, -EINVAL on bad args.
 */
int eas_heap_add_region(struct eas_heap *heap, void *start, size_t size);

/**
 * @brief Allocate @p bytes from the heap.
 *
 * @param heap  Heap descriptor pointer.
 * @param bytes Number of bytes to allocate (0 returns NULL).
 * @return Pointer aligned to EAS_HEAP_ALIGN, or NULL on failure.
 */
void *eas_heap_malloc(struct eas_heap *heap, size_t bytes);

/**
 * @brief Allocate aligned memory from the heap.
 *
 * @param heap  Heap descriptor pointer.
 * @param align Alignment in bytes (power of 2, >= EAS_HEAP_ALIGN).
 *              0 is treated as EAS_HEAP_ALIGN.
 * @param bytes Number of bytes to allocate.
 * @return Aligned pointer, or NULL on failure.
 */
void *eas_heap_aligned_alloc(struct eas_heap *heap, size_t align, size_t bytes);

/**
 * @brief Allocate zero-initialized memory.
 *
 * @param heap  Heap descriptor pointer.
 * @param n     Number of elements.
 * @param size  Size of each element.
 * @return Zeroed pointer, or NULL on failure.
 */
void *eas_heap_calloc(struct eas_heap *heap, size_t n, size_t size);

/**
 * @brief Change the size of a previously allocated block.
 *
 * @param heap Heap descriptor pointer.
 * @param ptr   Pointer returned by eas_heap_malloc/calloc/realloc, or NULL.
 * @param bytes New size; 0 frees @p ptr and returns NULL.
 * @return New pointer (may differ from @p ptr), or NULL on failure.
 */
void *eas_heap_realloc(struct eas_heap *heap, void *ptr, size_t bytes);

/**
 * @brief Try to resize an allocation without moving it.
 *
 * Succeeds when the block can grow by absorbing the physically
 * following free chunk (or the request is a shrink, which never
 * moves).  On success @p ptr stays valid with at least @p bytes
 * usable and no copy ever happens -- the building block a locking
 * front-end uses to keep realloc's memcpy out of its critical
 * section (mm.c does exactly that).
 *
 * @param heap  Heap descriptor pointer.
 * @param ptr   Pointer returned by an alloc API.
 * @param bytes New size (must be nonzero).
 * @return true if resized in place, false when the block must move
 *         (or @p ptr is invalid).
 */
bool eas_heap_resize_inplace(struct eas_heap *heap, void *ptr, size_t bytes);

/**
 * @brief Return memory to the heap.
 *
 * @param heap Heap descriptor pointer.
 * @param ptr  Pointer returned by an alloc API, or NULL (no-op).
 */
void eas_heap_free(struct eas_heap *heap, void *ptr);

/**
 * @brief Get usable size of an allocation.
 *
 * Returns the number of bytes the user may safely write starting at @p ptr,
 * which may be slightly larger than the requested size due to alignment.
 *
 * @param heap Heap descriptor pointer.
 * @param ptr  Pointer returned by an alloc API.
 * @return Usable bytes, or 0 if @p ptr is invalid.
 */
size_t eas_heap_usable_size(struct eas_heap *heap, void *ptr);

/**
 * @brief Query heap statistics.
 *
 * @param heap Heap descriptor pointer.
 * @param info Output stats.
 * @return 0 on success, -EINVAL if @p info is NULL.
 */
int eas_heap_info_get(struct eas_heap *heap, struct eas_heap_info *info);

/**
 * @brief Validate heap integrity.
 *
 * Walks all chunks in all regions checking linkage and metadata.
 * Intended for debugging; may be O(n).
 *
 * @param heap Heap descriptor pointer.
 * @return true if consistent, false on corruption.
 */
bool eas_heap_validate(struct eas_heap *heap);

#ifdef __cplusplus
}
#endif

#endif /* EAS_MM_HEAP_H */
