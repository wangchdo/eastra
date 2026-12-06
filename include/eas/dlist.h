/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Slim doubly-linked list implementation
 *
 * Sentinel-based circular doubly-linked list.  Unlike @ref mlist,
 * nodes carry only next/prev pointers -- no owning-list back-pointer
 * and no node counter -- so each node is exactly two pointers wide.
 *
 * Trade-offs vs. mlist:
 *   - Smaller per-node overhead (2 pointers vs. 3 pointers + count).
 *   - O(1) push/pop/insert/remove.
 *   - O(N) length query (walk the list).
 *   - No cheap "which list does this node belong to?" test; only a
 *     coarse "is this node currently linked?" check via
 *     dlist_node_in_list().
 *
 * Use dlist when memory is tight and per-list membership queries
 * are not needed; use mlist when O(1) length / membership is
 * required.
 */

#ifndef DLIST_H
#define DLIST_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

struct dlist_node {
	struct dlist_node *next;
	struct dlist_node *prev;
};

struct dlist {
	struct dlist_node head; /* sentinel node */
};

#define dlist_entry(ptr, type, member) ((type *)((uintptr_t)(ptr) - offsetof(type, member)))

#define DLIST_INIT(name)                           \
	{                                          \
		{                                  \
			&(name).head, &(name).head \
		}                                  \
	}

#define DLIST_DECLARE(name) struct dlist name = DLIST_INIT(name)

#define DLIST_NODE_INIT(name) {NULL, NULL}

static inline void dlist_init(struct dlist *list)
{
	list->head.next = &list->head;
	list->head.prev = &list->head;
}

static inline void dlist_node_init(struct dlist_node *node)
{
	node->prev = NULL;
	node->next = NULL;
}

static inline bool dlist_is_empty(const struct dlist *list)
{
	return list->head.next == &list->head;
}

static inline bool dlist_node_in_list(const struct dlist_node *node)
{
	return node->next != NULL && node->prev != NULL;
}

static inline struct dlist_node *dlist_peek_head(struct dlist *list)
{
	struct dlist_node *first = list->head.next;
	return (first == &list->head) ? NULL : first;
}

static inline struct dlist_node *dlist_peek_tail(struct dlist *list)
{
	struct dlist_node *last = list->head.prev;
	return (last == &list->head) ? NULL : last;
}

static inline void dlist_add(struct dlist_node *node, struct dlist_node *prev,
			     struct dlist_node *next)
{
	node->prev = prev;
	node->next = next;
	prev->next = node;
	next->prev = node;
}

static inline void dlist_append(struct dlist *list, struct dlist_node *node)
{
	dlist_add(node, list->head.prev, &list->head);
}

static inline void dlist_prepend(struct dlist *list, struct dlist_node *node)
{
	dlist_add(node, &list->head, list->head.next);
}

static inline void dlist_insert_after(struct dlist_node *after, struct dlist_node *node)
{
	dlist_add(node, after, after->next);
}

static inline void dlist_insert_before(struct dlist_node *before, struct dlist_node *node)
{
	dlist_add(node, before->prev, before);
}

static inline void dlist_remove(struct dlist_node *node)
{
	node->prev->next = node->next;
	node->next->prev = node->prev;
	node->prev = NULL;
	node->next = NULL;
}

static inline struct dlist_node *dlist_remove_head(struct dlist *list)
{
	struct dlist_node *node = dlist_peek_head(list);
	if (node != NULL)
		dlist_remove(node);
	return node;
}

static inline struct dlist_node *dlist_remove_tail(struct dlist *list)
{
	struct dlist_node *node = dlist_peek_tail(list);
	if (node != NULL)
		dlist_remove(node);
	return node;
}

static inline unsigned int dlist_length(const struct dlist *list)
{
	unsigned int n = 0;
	const struct dlist_node *pos;
	for (pos = list->head.next; pos != &list->head; pos = pos->next)
		n++;
	return n;
}

#define dlist_for_each(list, node) \
	for ((node) = (list)->head.next; (node) != &(list)->head; (node) = (node)->next)

#define dlist_for_each_safe(list, node, tmp)                                            \
	for ((node) = (list)->head.next, (tmp) = (node)->next; (node) != &(list)->head; \
	     (node) = (tmp), (tmp) = (node)->next)

#define dlist_for_each_entry(list, entry, type, member)              \
	for ((entry) = dlist_entry((list)->head.next, type, member); \
	     &(entry)->member != &(list)->head;                      \
	     (entry) = dlist_entry((entry)->member.next, type, member))

#define dlist_for_each_entry_safe(list, entry, tmp, type, member)    \
	for ((entry) = dlist_entry((list)->head.next, type, member), \
	    (tmp) = dlist_entry((entry)->member.next, type, member); \
	     &(entry)->member != &(list)->head;                      \
	     (entry) = (tmp), (tmp) = dlist_entry((entry)->member.next, type, member))

#endif /* DLIST_H */
