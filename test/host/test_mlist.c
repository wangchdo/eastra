/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for include/eas/mlist.h.
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <eas/mlist.h>

struct item {
	int v;
	struct mlist_node node;
};

static void test_init_empty(void)
{
	struct mlist list;
	mlist_init(&list);

	assert(mlist_is_empty(&list));
	assert(mlist_length(&list) == 0);
	assert(mlist_peek_head(&list) == NULL);
	assert(mlist_peek_tail(&list) == NULL);

	MLIST_DECLARE(l2);
	assert(mlist_is_empty(&l2));

	printf("  init/empty OK\n");
}

static void test_append_prepend(void)
{
	struct mlist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	mlist_init(&list);
	mlist_append(&list, &a.node);
	mlist_append(&list, &b.node);
	mlist_prepend(&list, &c.node);

	/* Order should now be: c, a, b */
	assert(mlist_length(&list) == 3);
	assert(!mlist_is_empty(&list));

	struct mlist_node *n = mlist_peek_head(&list);
	assert(mlist_entry(n, struct item, node)->v == 3);
	n = n->next;
	assert(mlist_entry(n, struct item, node)->v == 1);
	n = n->next;
	assert(mlist_entry(n, struct item, node)->v == 2);

	assert(mlist_entry(mlist_peek_tail(&list), struct item, node)->v == 2);

	printf("  append/prepend OK\n");
}

static void test_insert(void)
{
	struct mlist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	mlist_init(&list);
	mlist_append(&list, &a.node);
	mlist_append(&list, &c.node);

	/* Insert b between a and c */
	mlist_insert_after(&list, &a.node, &b.node);
	assert(mlist_length(&list) == 3);

	struct mlist_node *n = mlist_peek_head(&list);
	assert(mlist_entry(n, struct item, node)->v == 1);
	assert(mlist_entry(n->next, struct item, node)->v == 2);
	assert(mlist_entry(n->next->next, struct item, node)->v == 3);

	/* Insert before b */
	struct item x = {99, {0}};
	mlist_insert_before(&list, &b.node, &x.node);
	/* Order: a, x, b, c */
	n = mlist_peek_head(&list);
	assert(mlist_entry(n, struct item, node)->v == 1);
	assert(mlist_entry(n->next, struct item, node)->v == 99);
	assert(mlist_entry(n->next->next, struct item, node)->v == 2);
	assert(mlist_entry(n->next->next->next, struct item, node)->v == 3);

	printf("  insert OK\n");
}

static void test_remove(void)
{
	struct mlist list;
	struct item a = {1, {0}}, b = {2, {0}}, c = {3, {0}};

	mlist_init(&list);
	mlist_append(&list, &a.node);
	mlist_append(&list, &b.node);
	mlist_append(&list, &c.node);

	/* Remove middle */
	mlist_remove(&b.node);
	assert(mlist_length(&list) == 2);
	assert(!mlist_node_in_list(&b.node));
	assert(mlist_node_in(&a.node, &list));

	/* Remove head/tail */
	assert(mlist_remove_head(&list) == &a.node);
	assert(mlist_remove_tail(&list) == &c.node);
	assert(mlist_is_empty(&list));
	assert(mlist_remove_head(&list) == NULL);
	assert(mlist_remove_tail(&list) == NULL);

	printf("  remove OK\n");
}

static void test_membership(void)
{
	struct mlist l1, l2;
	struct item a = {1, {0}};

	mlist_init(&l1);
	mlist_init(&l2);
	mlist_node_init(&a.node);
	assert(!mlist_node_in_list(&a.node));

	mlist_append(&l1, &a.node);
	assert(mlist_node_in_list(&a.node));
	assert(mlist_node_in(&a.node, &l1));
	assert(!mlist_node_in(&a.node, &l2));

	mlist_remove(&a.node);
	assert(!mlist_node_in_list(&a.node));
	assert(!mlist_node_in(&a.node, &l1));

	printf("  membership OK\n");
}

static void test_iterate(void)
{
	struct mlist list;
	struct item items[5];

	mlist_init(&list);
	for (int i = 0; i < 5; i++) {
		items[i].v = i;
		mlist_append(&list, &items[i].node);
	}

	/* mlist_for_each */
	int expected = 0;
	struct mlist_node *n;
	mlist_for_each(&list, n) {
		assert(mlist_entry(n, struct item, node)->v == expected++);
	}
	assert(expected == 5);

	/* mlist_for_each_entry */
	expected = 0;
	struct item *it;
	mlist_for_each_entry(&list, it, struct item, node) {
		assert(it->v == expected++);
	}
	assert(expected == 5);

	/* mlist_for_each_safe -- remove every element while iterating */
	struct mlist_node *tmp;
	mlist_for_each_safe(&list, n, tmp) {
		mlist_remove(n);
	}
	assert(mlist_is_empty(&list));

	printf("  iterate OK\n");
}

int main(void)
{
	test_init_empty();
	test_append_prepend();
	test_insert();
	test_remove();
	test_membership();
	test_iterate();

	printf("\nAll mlist tests passed.\n");
	return 0;
}
