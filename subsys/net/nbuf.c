/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Network buffer (nbuf) implementation
 *
 * Each node is a single allocation with headroom, reference counting,
 * and push/pull/append operations:
 *
 *   [struct nbuf] [headroom] [payload ...]
 *
 * The struct is placed at the start of the allocation so a single
 * eas_malloc / eas_free pair manages the entire object.
 *
 * Nodes chain into one packet via ->next with the lwip pbuf
 * invariant tot_len == len + (next ? next->tot_len : 0); the chain
 * operations (cat / chain / pullup / copy helpers) live here too.
 *
 * Allocations prefer the devicetree-described static pool set
 * (eas,nbuf-pools: blocks, no heap lock from the RX interrupt) --
 * first fit over the capacity-ascending table, a full pool falling
 * through to the next class -- and fall back to the heap.
 */

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/arch.h>
#include <eas/compiler.h>
#include <eas/mm.h>

#include <eas/net/nbuf.h>

#include <generated/dt_devices.h>

#include "memp.h"
#include "nbuf.h"

/* The eas,nbuf-pools instance (extern in dt_devices.h) exists only
 * when board.dts describes one; boards without it run every nbuf on
 * the heap.  Referenced by its template-guaranteed symbol, not the
 * DT_<label> macro, so an unlabeled node still works. */

void nbuf_init(void)
{
#ifdef DT_HAS_NBUF
	for (unsigned int i = 0; i < dt_nbuf_0.count; i++)
		memp_init(dt_nbuf_0.pools[i]);
#endif
}

/* Serve one pool block, or NULL.  Pool state is shared with the RX
 * interrupt, so the alloc/free critical sections must lock
 * interrupts, not the net mutex.  The helpers (and the whole static
 * pool set) exist only when the devicetree describes one -- boards
 * without the eas,nbuf-pools node run every nbuf on the heap. */
#ifdef DT_HAS_NBUF
static struct nbuf *pool_alloc(const struct memp_des *pool)
{
	unsigned int flag = arch_irq_lock();
	struct nbuf *nb = memp_alloc(pool);

	arch_irq_restore(flag);
	return nb;
}

static void pool_free(const struct memp_des *pool, struct nbuf *nb)
{
	unsigned int flag = arch_irq_lock();

	memp_free(pool, nb);
	arch_irq_restore(flag);
}
#endif /* DT_HAS_NBUF */

static inline void nbuf_fill(struct nbuf *nb, uint16_t headroom, uint16_t size)
{
	nb->next = NULL;
	nb->head = (uint8_t *)eas_align_up_ptr(nb + 1, NBUF_ALIGN);
	nb->payload = nb->head + headroom;
	nb->size = headroom + size;
	nb->len = 0;
	nb->tot_len = 0;
	nb->ref = 1;
	nb->flags = 0;
}

struct nbuf *nbuf_alloc(uint16_t headroom, uint16_t size)
{
#ifdef DT_HAS_NBUF
	uint32_t need = (uint32_t)headroom + size;

	/* First fit over the capacity-ascending table: the smallest class
	 * that fits serves the request, a full class falls through to the
	 * next larger one, and the heap is the last resort.  Capacity is
	 * the block size minus the nbuf header overhead. */
	for (unsigned int i = 0; i < dt_nbuf_0.count; i++) {
		const struct memp_des *des = dt_nbuf_0.pools[i];
		uint32_t capacity = (uint32_t)des->size - NBUF_POOL_OVERHEAD;

		if (need > capacity)
			continue;
		struct nbuf *nb = pool_alloc(des);

		if (nb != NULL) {
			nbuf_fill(nb, headroom, size);
			return nb;
		}
	}
#endif
	{
		size_t total = NBUF_POOL_OVERHEAD + headroom + size;
		struct nbuf *nb = eas_malloc(total);

		if (nb == NULL)
			return NULL;
		nbuf_fill(nb, headroom, size);
		return nb;
	}
}

/* Return one node's storage to its pool or the heap.  Only called
 * once the node's ref hit zero. */
static void nbuf_dealloc(struct nbuf *nb)
{
#ifdef DT_HAS_NBUF
	uint8_t *block = (uint8_t *)nb;

	for (unsigned int i = 0; i < dt_nbuf_0.count; i++) {
		const struct memp_des *des = dt_nbuf_0.pools[i];
		uint8_t *end = des->mem + (uint32_t)des->num * des->size;

		if (block >= des->mem && block < end) {
			pool_free(des, nb);
			return;
		}
	}
#endif
	eas_free(nb);
}

void nbuf_free(struct nbuf *nb)
{
	/* lwip pbuf_free walk: decrement each node's reference and
	 * release the zero-count ones, stopping at the first survivor
	 * -- a tail shared via nbuf_chain() keeps its chain alive, and
	 * a reffed head pins the whole chain behind it. */
	while (nb != NULL) {
		if (--nb->ref != 0)
			return;
		struct nbuf *next = nb->next;

		nbuf_dealloc(nb);
		nb = next;
	}
}

void nbuf_cat(struct nbuf *h, struct nbuf *t)
{
	if (h == NULL || t == NULL || h == t)
		return;

	struct nbuf *p;

	/* The ->next link absorbs the caller's reference on t, so no
	 * refcount change: walk to the tail fixing every tot_len. */
	for (p = h; p->next != NULL; p = p->next)
		p->tot_len = (uint16_t)(p->tot_len + t->tot_len);
	p->tot_len = (uint16_t)(p->tot_len + t->tot_len);
	p->next = t;
}

void nbuf_chain(struct nbuf *h, struct nbuf *t)
{
	if (h == NULL || t == NULL || h == t)
		return;
	nbuf_cat(h, t);
	nbuf_ref(t);
}

size_t nbuf_copyout(const struct nbuf *nb, uint16_t offset, void *dst, size_t len)
{
	uint8_t *out = dst;
	size_t copied = 0;

	for (; nb != NULL && len != 0; nb = nb->next) {
		if (offset >= nb->len) {
			offset = (uint16_t)(offset - nb->len);
			continue;
		}
		size_t take = (size_t)nb->len - offset;

		if (take > len)
			take = len;
		memcpy(out + copied, nb->payload + offset, take);
		copied += take;
		len -= take;
		offset = 0;
	}
	return copied;
}

net_err_t nbuf_copyin(struct nbuf *nb, uint16_t offset, const void *src, size_t len)
{
	if (nb == NULL || (size_t)offset + len > nb->tot_len)
		return NET_ERR_ARG;

	const uint8_t *in = src;

	for (; nb != NULL && len != 0; nb = nb->next) {
		if (offset >= nb->len) {
			offset = (uint16_t)(offset - nb->len);
			continue;
		}
		size_t take = (size_t)nb->len - offset;

		if (take > len)
			take = len;
		memcpy(nb->payload + offset, in, take);
		in += take;
		len -= take;
		offset = 0;
	}
	return NET_ERR_OK;
}

struct nbuf *nbuf_append(struct nbuf *nb, const void *data, size_t len)
{
	if (nb == NULL || (data == NULL && len != 0))
		return NULL;

	struct nbuf *last = nb;

	while (last->next != NULL)
		last = last->next;

	/* Fill the last node's free tail room first. */
	const uint8_t *src = data;
	uint16_t room = (uint16_t)((last->head + last->size) - (last->payload + last->len));

	if ((size_t)room > len)
		room = (uint16_t)len;
	if (room != 0) {
		memcpy(last->payload + last->len, src, room);
		/* tot_len counts everything behind a node: bytes grown
		 * into the last node's tail must raise it on every node
		 * of the chain, not just the last. */
		for (struct nbuf *p = nb;; p = p->next) {
			p->tot_len = (uint16_t)(p->tot_len + room);
			if (p == last)
				break;
		}
		last->len += room;
		src += room;
		len -= room;
	}
	/* Whatever remains goes into one new tail node. */
	if (len != 0) {
		if (len > 0xFFFFu)
			return NULL;
		struct nbuf *tail = nbuf_alloc(0, (uint16_t)len);

		if (tail == NULL)
			return NULL;
		memcpy(nbuf_put(tail, (uint16_t)len), src, len);
		nbuf_cat(nb, tail);
	}
	return nb;
}

struct nbuf *nbuf_pullup(struct nbuf *nb, uint16_t size)
{
	if (nb == NULL || nb->len >= size)
		return nb;
	if (nb->tot_len < size)
		return NULL;

	struct nbuf *head = nbuf_alloc(nbuf_headroom(nb), size);

	if (head == NULL)
		return NULL;
	/* The L2 tags (broadcast/multicast) live on the head node,
	 * and consumers check them (e.g. TCP drops multicast
	 * segments): the rebuilt head must carry them over. */
	head->flags = nb->flags;
	nbuf_copyout(nb, 0, nbuf_put(head, size), size);

	/* Split `size` bytes off the chain's front: nodes the prefix
	 * fully covers are released, the node it ends inside is
	 * trimmed and becomes the remainder head. */
	uint16_t skip = size;
	struct nbuf *rest = nb;

	while (skip != 0) {
		if (rest->len > skip) {
			nbuf_pull(rest, skip);
			break;
		}
		skip = (uint16_t)(skip - rest->len);
		rest = rest->next;
	}
	/* Sever and release the consumed nodes singly (a chain-unaware
	 * free would walk into the surviving remainder). */
	for (struct nbuf *cur = nb; cur != rest;) {
		struct nbuf *next = cur->next;

		cur->next = NULL;
		cur->tot_len = cur->len;
		nbuf_free(cur);
		cur = next;
	}
	head->next = rest;
	head->tot_len = (uint16_t)(size + (rest != NULL ? rest->tot_len : 0));
	return head;
}

struct nbuf *nbuf_pull_free(struct nbuf *nb, uint16_t size)
{
	struct nbuf *p = nb;

	while (size != 0 && p != NULL) {
		if (p->len > size) {
			nbuf_pull(p, size);
			size = 0;
			break;
		}
		struct nbuf *f = p;

		size = (uint16_t)(size - p->len);
		p = p->next;
		f->next = NULL;
		f->tot_len = f->len;
		nbuf_free(f);
	}
	return p;
}

struct nbuf *nbuf_clone(const struct nbuf *nb)
{
	if (nb == NULL)
		return NULL;

	struct nbuf *copy = nbuf_alloc(nbuf_headroom(nb), nb->tot_len);

	if (copy == NULL)
		return NULL;
	copy->flags = nb->flags;
	nbuf_copyout(nb, 0, nbuf_put(copy, nb->tot_len), nb->tot_len);
	return copy;
}

struct nbuf *nbuf_coalesce(struct nbuf *nb)
{
	if (nb == NULL || nb->next == NULL)
		return nb;

	struct nbuf *flat = nbuf_clone(nb);

	if (flat == NULL)
		return NULL;
	nbuf_free(nb);
	return flat;
}

void *nbuf_push(struct nbuf *nb, uint16_t size)
{
	if (nb == NULL)
		return NULL;
	if (nbuf_headroom(nb) < size)
		return NULL;
	nb->payload -= size;
	nb->len += size;
	nb->tot_len += size;
	return nb->payload;
}

void *nbuf_pull(struct nbuf *nb, uint16_t size)
{
	if (nb == NULL || size > nb->len)
		return NULL;
	void *old = nb->payload;

	nb->payload += size;
	nb->len -= size;
	nb->tot_len -= size;
	return old;
}

void *nbuf_data(const struct nbuf *nb, uint16_t offset)
{
	if (nb == NULL || offset > nb->len)
		return NULL;
	return nb->payload + offset;
}

void *nbuf_put(struct nbuf *nb, uint16_t size)
{
	if (nb == NULL)
		return NULL;
	if ((uint32_t)nb->len + size > nb->size)
		return NULL;
	void *old = nb->payload + nb->len;

	nb->len += size;
	nb->tot_len += size;
	return old;
}
