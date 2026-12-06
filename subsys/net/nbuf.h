/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DT-described nbuf pool set (internal to subsys/net)
 *
 * The eas,nbuf-pools devicetree node declares a set of static nbuf
 * pools (one child per pool: payload budget and block count); the
 * nbuf.dt.jinja2 template renders the blocks and this table
 * shape from it.  Everything about a pool -- its free list, block
 * range (mem + num * size) and capacity (size minus the nbuf header
 * overhead) -- lives in struct memp_des, so the table is plain
 * memp_des pointers and nbuf.c serves allocations first-fit over the
 * capacity-ascending set.
 */

#ifndef NET_NBUF_POOLS_INTERNAL_H
#define NET_NBUF_POOLS_INTERNAL_H

#include <stddef.h>
#include <stdint.h>

#include <eas/compiler.h>
#include <eas/net/nbuf.h>

#include "memp.h"

#if CONFIG_NET_NBUF_ALIGN
#define NBUF_ALIGN CONFIG_NET_NBUF_ALIGN
#else
#define NBUF_ALIGN (2U * sizeof(void *))
#endif

/** Bytes of every pool block that are not usable payload: the nbuf
 *  header plus worst-case alignment padding below nbuf->head. */
#define NBUF_POOL_OVERHEAD (sizeof(struct nbuf) + eas_align_mask(NBUF_ALIGN))

/** Block array element size for a pool with @p payload budget. */
#define NBUF_POOL_BLOCK(payload) (NBUF_POOL_OVERHEAD + NET_NBUF_HEADROOM + (payload))

/** One eas,nbuf-pools instance: its pool descriptors sorted by
 *  ascending capacity.  A pool's capacity follows from its block
 *  size (size minus NBUF_POOL_OVERHEAD), so no redundant copy. */
struct nbuf_pools {
	const struct memp_des *const *pools;
	unsigned int count;
};

#endif /* NET_NBUF_POOLS_INTERNAL_H */
