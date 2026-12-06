/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief memory pool implementation
 *
 */

#include "memp.h"

void memp_init(const struct memp_des *memp)
{
	struct memp_block **free = memp->free;
	*free = NULL;
	for (int i = 0; i < memp->num; i++) {
		struct memp_block *b = (struct memp_block *)(memp->mem + memp->size * i);
		b->next = *free;
		*free = b;
	}
}

void *memp_alloc(const struct memp_des *memp)
{
	struct memp_block **free = memp->free;
	if (*free == NULL)
		return NULL;
	struct memp_block *b = *free;
	*free = b->next;
	return b;
}

void memp_free(const struct memp_des *memp, void *mem)
{
	struct memp_block **free = memp->free;
	struct memp_block *b = (struct memp_block *)mem;
	b->next = *free;
	*free = b;
}
