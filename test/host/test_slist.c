/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for include/eas/slist.h.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <eas/slist.h>

struct item {
	int v;
	struct slist_node node;
};

static void test_init_empty(void)
{
	struct slist list;
	slist_init(&list);

	assert(slist_is_empty(&list));
	assert(slist_length(&list) == 0);
	assert(slist_peek_head(&list) == NULL);
	assert(slist_peek_tail(&list) == NULL);

	SLIST_DECLARE(l2);
	assert(slist_is_empty(&l2));

	printf("  init/empty OK\n");
}

static void test_append_prepend(void)
{
	struct slist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	slist_init(&list);
	slist_append(&list, &a.node);
	slist_append(&list, &b.node);
	slist_prepend(&list, &c.node);

	/* Order: c, a, b */
	assert(slist_length(&list) == 3);

	struct slist_node *n = slist_peek_head(&list);
	assert(slist_entry(n, struct item, node)->v == 3);
	n = slist_peek_next(n);
	assert(slist_entry(n, struct item, node)->v == 1);
	n = slist_peek_next(n);
	assert(slist_entry(n, struct item, node)->v == 2);
	assert(slist_peek_next(n) == NULL);

	assert(slist_entry(slist_peek_tail(&list), struct item, node)->v == 2);

	printf("  append/prepend OK\n");
}

static void test_insert_after(void)
{
	struct slist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	slist_init(&list);
	slist_append(&list, &a.node);
	slist_append(&list, &c.node);

	/* Insert b between a and c */
	slist_insert_after(&a.node, &b.node);
	assert(slist_length(&list) == 3);

	struct slist_node *n = slist_peek_head(&list);
	assert(slist_entry(n, struct item, node)->v == 1);
	n = n->next;
	assert(slist_entry(n, struct item, node)->v == 2);
	n = n->next;
	assert(slist_entry(n, struct item, node)->v == 3);

	/* Insert at the tail via insert_after */
	struct item d = {4, {0}};
	slist_insert_after(&c.node, &d.node);
	assert(slist_entry(slist_peek_tail(&list), struct item, node)->v == 4);

	printf("  insert_after OK\n");
}

static void test_remove(void)
{
	struct slist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	slist_init(&list);
	slist_append(&list, &a.node);
	slist_append(&list, &b.node);
	slist_append(&list, &c.node);

	/* Remove middle */
	assert(slist_remove(&list, &b.node) == true);
	assert(slist_length(&list) == 2);
	/* Removing again should fail */
	assert(slist_remove(&list, &b.node) == false);

	/* Remove head via remove_head */
	assert(slist_remove_head(&list) == &a.node);
	assert(slist_length(&list) == 1);

	/* Remove last remaining */
	assert(slist_remove(&list, &c.node) == true);
	assert(slist_is_empty(&list));

	/* Remove from empty */
	assert(slist_remove_head(&list) == NULL);

	printf("  remove OK\n");
}

static void test_iterate(void)
{
	struct slist list;
	struct item items[5];

	slist_init(&list);
	for (int i = 0; i < 5; i++) {
		items[i].v = i;
		slist_append(&list, &items[i].node);
	}

	int expected = 0;
	struct slist_node *n;
	slist_for_each(&list, n) {
		assert(slist_entry(n, struct item, node)->v == expected++);
	}
	assert(expected == 5);

	/* for_each_entry */
	expected = 0;
	struct item *it;
	slist_for_each_entry(&list, it, struct item, node) {
		assert(it->v == expected++);
	}
	assert(expected == 5);

	/* for_each_safe -- remove every element */
	struct slist_node *tmp;
	slist_for_each_safe(&list, n, tmp) {
		slist_remove(&list, n);
	}
	assert(slist_is_empty(&list));

	printf("  iterate OK\n");
}

int main(void)
{
	test_init_empty();
	test_append_prepend();
	test_insert_after();
	test_remove();
	test_iterate();

	printf("\nAll slist tests passed.\n");
	return 0;
}
