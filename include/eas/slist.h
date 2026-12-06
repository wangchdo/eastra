/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Singly-linked list implementation
 *
 * Headless singly-linked list.  The list is represented by a
 * @ref slist descriptor containing only the head pointer; nodes
 * carry only a single @c next pointer.  The end of the list is
 * marked by @c NULL.
 *
 * There is no tail cache, so:
 *   - Per-node overhead is one pointer.
 *   - prepend / remove-head are O(1).
 *   - append / peek-tail / remove-arbitrary / length are O(N).
 *
 * Use slist for lightweight LIFO stacks or simple FIFO queues
 * where memory footprint matters more than tail-side performance.
 */

#ifndef SLIST_H
#define SLIST_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

struct slist_node {
	struct slist_node *next;
};

struct slist {
	struct slist_node *head;
};

#define slist_entry(ptr, type, member) ((type *)((uintptr_t)(ptr) - offsetof(type, member)))

#define SLIST_INIT(name) {NULL}

#define SLIST_DECLARE(name) struct slist name = SLIST_INIT(name)

#define SLIST_NODE_INIT(name) {NULL}

static inline void slist_init(struct slist *list)
{
	list->head = NULL;
}

static inline void slist_node_init(struct slist_node *node)
{
	node->next = NULL;
}

static inline bool slist_is_empty(const struct slist *list)
{
	return list->head == NULL;
}

static inline struct slist_node *slist_peek_head(const struct slist *list)
{
	return list->head;
}

static inline struct slist_node *slist_peek_tail(const struct slist *list)
{
	struct slist_node *pos = list->head;
	if (pos == NULL)
		return NULL;
	while (pos->next != NULL)
		pos = pos->next;
	return pos;
}

static inline struct slist_node *slist_peek_next(const struct slist_node *node)
{
	return node->next;
}

static inline void slist_prepend(struct slist *list, struct slist_node *node)
{
	node->next = list->head;
	list->head = node;
}

static inline void slist_append(struct slist *list, struct slist_node *node)
{
	node->next = NULL;
	if (list->head == NULL) {
		list->head = node;
		return;
	}
	struct slist_node *pos = list->head;
	while (pos->next != NULL)
		pos = pos->next;
	pos->next = node;
}

static inline void slist_insert_after(struct slist_node *after, struct slist_node *node)
{
	node->next = after->next;
	after->next = node;
}

static inline struct slist_node *slist_remove_head(struct slist *list)
{
	struct slist_node *node = list->head;
	if (node != NULL) {
		list->head = node->next;
		node->next = NULL;
	}
	return node;
}

/**
 * @brief Remove @p node from @p list.
 *
 * O(N) because the previous node has to be located by walking the list.
 * Returns true if the node was found and removed, false otherwise.
 */
static inline bool slist_remove(struct slist *list, struct slist_node *node)
{
	struct slist_node *prev = NULL;
	struct slist_node *pos;

	for (pos = list->head; pos != NULL; pos = pos->next) {
		if (pos == node) {
			if (prev == NULL)
				list->head = node->next;
			else
				prev->next = node->next;
			node->next = NULL;
			return true;
		}
		prev = pos;
	}
	return false;
}

static inline unsigned int slist_length(const struct slist *list)
{
	unsigned int n = 0;
	const struct slist_node *pos;
	for (pos = list->head; pos != NULL; pos = pos->next)
		n++;
	return n;
}

#define slist_for_each(list, node) \
	for ((node) = (list)->head; (node) != NULL; (node) = (node)->next)

#define slist_for_each_safe(list, node, tmp)                                        \
	for ((node) = (list)->head, (tmp) = ((node) != NULL) ? (node)->next : NULL; \
	     (node) != NULL; (node) = (tmp), (tmp) = ((node) != NULL) ? (node)->next : NULL)

#define slist_for_each_entry(list, entry, type, member)                                           \
	for ((entry) = ((list)->head != NULL) ? slist_entry((list)->head, type, member) : NULL;   \
	     (entry) != NULL; (entry) = ((entry)->member.next != NULL)                            \
						? slist_entry((entry)->member.next, type, member) \
						: NULL)

#define slist_for_each_entry_safe(list, entry, tmp, type, member)                               \
	for ((entry) = ((list)->head != NULL) ? slist_entry((list)->head, type, member) : NULL, \
	    (tmp) = ((entry) != NULL && (entry)->member.next != NULL)                           \
			    ? slist_entry((entry)->member.next, type, member)                   \
			    : NULL;                                                             \
	     (entry) != NULL;                                                                   \
	     (entry) = (tmp), (tmp) = ((entry) != NULL && (entry)->member.next != NULL)         \
					      ? slist_entry((entry)->member.next, type, member) \
					      : NULL)

#endif /* SLIST_H */
