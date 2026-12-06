/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief mempool layer internal interface
 *
 * Declared in subsys/net (not the public include tree); entries here
 * are only used by other net-subsystem translation units.
 */

#ifndef MEMPOOL_INTERNAL_H
#define MEMPOOL_INTERNAL_H

#include <stdint.h>
#include <stddef.h>

#include <eas/compiler.h>

#define MEMP_DEFAULT_ALIGN sizeof(void *)

struct memp_block {
	struct memp_block *next;
};

struct memp_des {
	uint16_t size;
	uint16_t num;
	struct memp_block **free;
	uint8_t *mem;
};

void memp_init(const struct memp_des *memp);
void *memp_alloc(const struct memp_des *memp);
void memp_free(const struct memp_des *memp, void *mem);

#define MEMPOOL_DECLARE_ALIGN(pool, block_num, block_size, align)                               \
	static __attribute__((                                                                  \
		aligned(align))) uint8_t pool##mem[block_num][eas_align_up(block_size, align)]; \
	static struct memp_block *pool##_free = NULL;                                           \
	static const struct memp_des pool##_pool_des = {                                        \
		.size = (eas_align_up(block_size, align)),                                      \
		.num = (block_num),                                                             \
		.free = &pool##_free,                                                           \
		.mem = (uint8_t *)pool##mem,                                                    \
	}

#define MEMPOOL_DECLARE(pool, block_num, block_size) \
	MEMPOOL_DECLARE_ALIGN(pool, block_num, block_size, MEMP_DEFAULT_ALIGN)

#define MEMPOOL_DESC(pool) &pool##_pool_des

#endif /* MEMPOOL_INTERNAL_H */