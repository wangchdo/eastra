/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Doubly-linked list implementation
 *
 * Sentinel-based circular doubly-linked list with O(1) append/prepend/
 * insert/remove and O(1) length query. The sentinel node reuses its third
 * union slot for the node counter, avoiding any wasted space.
 */

#ifndef MLIST_H
#define MLIST_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

struct mlist;

struct mlist_node {
	struct mlist_node *next;
	struct mlist_node *prev;
	union {
		struct mlist *list;      /* node: owning list */
		volatile uint32_t count; /* sentinel: node count */
	};
};

struct mlist {
	struct mlist_node head; /* sentinel node */
};

#define mlist_entry(ptr, type, member) ((type *)((uintptr_t)(ptr) - offsetof(type, member)))

#define MLIST_INIT(name)                                         \
	{                                                        \
		{                                                \
			&(name).head, &(name).head, {.count = 0} \
		}                                                \
	}

#define MLIST_DECLARE(name) struct mlist name = MLIST_INIT(name)

#define MLIST_NODE_INIT(name)        \
	{                            \
		NULL, NULL,          \
		{                    \
			.list = NULL \
		}                    \
	}

static inline void mlist_init(struct mlist *list)
{
	list->head.next = &list->head;
	list->head.prev = &list->head;
	list->head.count = 0;
}

static inline void mlist_node_init(struct mlist_node *node)
{
	node->prev = NULL;
	node->next = NULL;
	node->list = NULL;
}

static inline bool mlist_is_empty(const struct mlist *list)
{
	return list->head.count == 0;
}

static inline bool mlist_node_in_list(const struct mlist_node *node)
{
	return node->list != NULL;
}

static inline bool mlist_node_in(const struct mlist_node *node, const struct mlist *list)
{
	return node->list == list;
}

static inline struct mlist_node *mlist_peek_head(struct mlist *list)
{
	struct mlist_node *first = list->head.next;
	return (first == &list->head) ? NULL : first;
}

static inline struct mlist_node *mlist_peek_tail(struct mlist *list)
{
	struct mlist_node *last = list->head.prev;
	return (last == &list->head) ? NULL : last;
}

static inline void mlist_add(struct mlist *list, struct mlist_node *node, struct mlist_node *prev,
			     struct mlist_node *next)
{
	node->prev = prev;
	node->next = next;
	node->list = list;
	prev->next = node;
	next->prev = node;
	list->head.count++;
}

static inline void mlist_append(struct mlist *list, struct mlist_node *node)
{
	mlist_add(list, node, list->head.prev, &list->head);
}

static inline void mlist_prepend(struct mlist *list, struct mlist_node *node)
{
	mlist_add(list, node, &list->head, list->head.next);
}

static inline void mlist_insert_after(struct mlist *list, struct mlist_node *after,
				      struct mlist_node *node)
{
	mlist_add(list, node, after, after->next);
}

static inline void mlist_insert_before(struct mlist *list, struct mlist_node *before,
				       struct mlist_node *node)
{
	mlist_add(list, node, before->prev, before);
}

static inline void mlist_remove(struct mlist_node *node)
{
	struct mlist *list = node->list;
	node->prev->next = node->next;
	node->next->prev = node->prev;
	node->prev = NULL;
	node->next = NULL;
	node->list = NULL;
	list->head.count--;
}

static inline struct mlist_node *mlist_remove_head(struct mlist *list)
{
	struct mlist_node *node = mlist_peek_head(list);
	if (node != NULL)
		mlist_remove(node);
	return node;
}

static inline struct mlist_node *mlist_remove_tail(struct mlist *list)
{
	struct mlist_node *node = mlist_peek_tail(list);
	if (node != NULL)
		mlist_remove(node);
	return node;
}

static inline unsigned int mlist_length(const struct mlist *list)
{
	return list->head.count;
}

#define mlist_for_each(list, node) \
	for ((node) = (list)->head.next; (node) != &(list)->head; (node) = (node)->next)

#define mlist_for_each_safe(list, node, tmp)                                            \
	for ((node) = (list)->head.next, (tmp) = (node)->next; (node) != &(list)->head; \
	     (node) = (tmp), (tmp) = (node)->next)

#define mlist_for_each_entry(list, entry, type, member)              \
	for ((entry) = mlist_entry((list)->head.next, type, member); \
	     &(entry)->member != &(list)->head;                      \
	     (entry) = mlist_entry((entry)->member.next, type, member))

#define mlist_for_each_entry_safe(list, entry, tmp, type, member)    \
	for ((entry) = mlist_entry((list)->head.next, type, member), \
	    (tmp) = mlist_entry((entry)->member.next, type, member); \
	     &(entry)->member != &(list)->head;                      \
	     (entry) = (tmp), (tmp) = mlist_entry((entry)->member.next, type, member))

#endif /* MLIST_H */
