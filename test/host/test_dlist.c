/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for include/eas/dlist.h.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <eas/dlist.h>

struct item {
	int v;
	struct dlist_node node;
};

static void test_init_empty(void)
{
	struct dlist list;
	dlist_init(&list);

	assert(dlist_is_empty(&list));
	assert(dlist_length(&list) == 0);
	assert(dlist_peek_head(&list) == NULL);
	assert(dlist_peek_tail(&list) == NULL);

	DLIST_DECLARE(l2);
	assert(dlist_is_empty(&l2));

	printf("  init/empty OK\n");
}

static void test_append_prepend(void)
{
	struct dlist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	dlist_init(&list);
	dlist_append(&list, &a.node);
	dlist_append(&list, &b.node);
	dlist_prepend(&list, &c.node);

	/* Order should now be: c, a, b */
	assert(dlist_length(&list) == 3);

	struct dlist_node *n = dlist_peek_head(&list);
	assert(dlist_entry(n, struct item, node)->v == 3);
	n = n->next;
	assert(dlist_entry(n, struct item, node)->v == 1);
	n = n->next;
	assert(dlist_entry(n, struct item, node)->v == 2);

	assert(dlist_entry(dlist_peek_tail(&list), struct item, node)->v == 2);

	printf("  append/prepend OK\n");
}

static void test_insert(void)
{
	struct dlist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	dlist_init(&list);
	dlist_append(&list, &a.node);
	dlist_append(&list, &c.node);

	/* Insert b between a and c */
	dlist_insert_after(&a.node, &b.node);
	assert(dlist_length(&list) == 3);

	struct dlist_node *n = dlist_peek_head(&list);
	assert(dlist_entry(n, struct item, node)->v == 1);
	assert(dlist_entry(n->next, struct item, node)->v == 2);
	assert(dlist_entry(n->next->next, struct item, node)->v == 3);

	struct item x = {99, {0}};
	dlist_insert_before(&b.node, &x.node);
	/* Order: a, x, b, c */
	n = dlist_peek_head(&list);
	assert(dlist_entry(n, struct item, node)->v == 1);
	assert(dlist_entry(n->next, struct item, node)->v == 99);
	assert(dlist_entry(n->next->next, struct item, node)->v == 2);
	assert(dlist_entry(n->next->next->next, struct item, node)->v == 3);

	printf("  insert OK\n");
}

static void test_remove(void)
{
	struct dlist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	dlist_init(&list);
	dlist_append(&list, &a.node);
	dlist_append(&list, &b.node);
	dlist_append(&list, &c.node);

	dlist_remove(&b.node);
	assert(dlist_length(&list) == 2);
	assert(!dlist_node_in_list(&b.node));
	assert(dlist_node_in_list(&a.node));

	assert(dlist_remove_head(&list) == &a.node);
	assert(dlist_remove_tail(&list) == &c.node);
	assert(dlist_is_empty(&list));
	assert(dlist_remove_head(&list) == NULL);
	assert(dlist_remove_tail(&list) == NULL);

	printf("  remove OK\n");
}

static void test_iterate(void)
{
	struct dlist list;
	struct item items[5];

	dlist_init(&list);
	for (int i = 0; i < 5; i++) {
		items[i].v = i;
		dlist_append(&list, &items[i].node);
	}

	/* for_each */
	int expected = 0;
	struct dlist_node *n;
	dlist_for_each(&list, n) {
		assert(dlist_entry(n, struct item, node)->v == expected++);
	}
	assert(expected == 5);

	/* for_each_entry */
	expected = 0;
	struct item *it;
	dlist_for_each_entry(&list, it, struct item, node) {
		assert(it->v == expected++);
	}
	assert(expected == 5);

	/* for_each_safe */
	struct dlist_node *tmp;
	dlist_for_each_safe(&list, n, tmp) {
		dlist_remove(n);
	}
	assert(dlist_is_empty(&list));

	printf("  iterate OK\n");
}

int main(void)
{
	test_init_empty();
	test_append_prepend();
	test_insert();
	test_remove();
	test_iterate();

	printf("\nAll dlist tests passed.\n");
	return 0;
}
