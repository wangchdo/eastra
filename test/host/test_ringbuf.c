/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for lib/utils/ringbuf.
 *
 *   gcc -Wall -Wextra -Werror -Iinclude -o test_ringbuf \
 *       test/test_ringbuf.c lib/utils/ringbuf.c
 */

#include <assert.h>
#include <stdio.h>
#include <string.h>
#include <eas/sys/ringbuf.h>

static void test_init(void)
{
	struct ringbuf rb;
	uint8_t buf[16];

	assert(ringbuf_init(&rb, buf, sizeof(buf)) == true);
	assert(ringbuf_get_size(&rb) == 0);
	assert(ringbuf_get_space(&rb) == sizeof(buf) - 1);
	assert(ringbuf_is_empty(&rb) == true);
	assert(ringbuf_is_full(&rb) == false);

	/* Invalid inputs */
	assert(ringbuf_init(NULL, buf, sizeof(buf)) == false);
	assert(ringbuf_init(&rb, NULL, sizeof(buf)) == false);
	assert(ringbuf_init(&rb, buf, 1) == false);

	printf("  init OK\n");
}

static void test_add_get(void)
{
	struct ringbuf rb;
	uint8_t buf[16];
	uint8_t in[8] = {0, 1, 2, 3, 4, 5, 6, 7};
	uint8_t out[8];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));

	/* Add + get */
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));
	assert(ringbuf_get_size(&rb) == sizeof(in));

	memset(out, 0, sizeof(out));
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == sizeof(out));
	assert(memcmp(in, out, sizeof(in)) == 0);
	assert(ringbuf_is_empty(&rb));

	printf("  add/get OK\n");
}

static void test_peek(void)
{
	struct ringbuf rb;
	uint8_t buf[16];
	uint8_t in[5] = {10, 20, 30, 40, 50};
	uint8_t out[5];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));

	/* Peek should not consume */
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), true) == sizeof(out));
	assert(memcmp(in, out, sizeof(in)) == 0);
	assert(ringbuf_get_size(&rb) == sizeof(in));

	/* Normal read should consume */
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == sizeof(out));
	assert(ringbuf_is_empty(&rb));

	printf("  peek OK\n");
}

static void test_wraparound(void)
{
	struct ringbuf rb;
	uint8_t buf[8];
	uint8_t in[5] = {1, 2, 3, 4, 5};
	uint8_t out[5];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));

	/* Fill and drain to move head/tail forward */
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == sizeof(out));
	assert(ringbuf_is_empty(&rb));

	/* Now write across the wrap boundary */
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));
	memset(out, 0, sizeof(out));
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == sizeof(out));
	assert(memcmp(in, out, sizeof(in)) == 0);

	printf("  wraparound OK\n");
}

static void test_full(void)
{
	struct ringbuf rb;
	uint8_t buf[8];
	uint8_t in[8] = {1, 2, 3, 4, 5, 6, 7, 8};
	uint8_t out[8];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));

	/* Capacity is size - 1 = 7 */
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == 7);
	assert(ringbuf_is_full(&rb));
	assert(ringbuf_get_space(&rb) == 0);

	/* Further writes fail */
	assert(ringbuf_add_data(&rb, 0, in, 1) == 0);

	/* Drain everything */
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == 7);
	assert(memcmp(in, out, 7) == 0);

	printf("  full OK\n");
}

static void test_empty(void)
{
	struct ringbuf rb;
	uint8_t buf[8];
	uint8_t out[4];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));
	assert(ringbuf_is_empty(&rb));

	/* Reading empty returns 0 */
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == 0);
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), true) == 0);

	printf("  empty OK\n");
}

static void test_partial(void)
{
	struct ringbuf rb;
	uint8_t buf[16];
	uint8_t in[10] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9};
	uint8_t out[10];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));

	/* Request more than available */
	memset(out, 0, sizeof(out));
	assert(ringbuf_get_data(&rb, 0, out, sizeof(out), false) == sizeof(in));
	assert(memcmp(in, out, sizeof(in)) == 0);

	/* Partial reads */
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));
	memset(out, 0, sizeof(out));
	assert(ringbuf_get_data(&rb, 0, out, 3, false) == 3);
	assert(out[0] == 0 && out[1] == 1 && out[2] == 2);
	assert(ringbuf_get_size(&rb) == sizeof(in) - 3);

	printf("  partial OK\n");
}

static void test_move_head_tail(void)
{
	struct ringbuf rb;
	uint8_t buf[16];
	uint8_t in[5] = {1, 2, 3, 4, 5};

	assert(ringbuf_init(&rb, buf, sizeof(buf)));
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));

	/* Advance tail (consume) */
	ringbuf_move_tail(&rb, 2);
	assert(ringbuf_get_size(&rb) == 3);

	/* Advance head (skip written bytes) */
	ringbuf_move_head(&rb, 2);
	assert(ringbuf_get_size(&rb) == 5);

	/* Move by 0 should be no-op */
	size_t sz = ringbuf_get_size(&rb);
	ringbuf_move_tail(&rb, 0);
	ringbuf_move_head(&rb, 0);
	assert(ringbuf_get_size(&rb) == sz);

	/* Over-moving should be ignored */
	ringbuf_move_tail(&rb, 100);
	assert(ringbuf_get_size(&rb) == sz);
	ringbuf_move_head(&rb, 100);
	assert(ringbuf_get_size(&rb) == sz);

	printf("  move head/tail OK\n");
}

static void test_trim(void)
{
	struct ringbuf rb;
	uint8_t buf[16];
	uint8_t in[8] = {1, 2, 3, 4, 5, 6, 7, 8};

	assert(ringbuf_init(&rb, buf, sizeof(buf)));
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));

	/* Trim off last 3 bytes */
	assert(ringbuf_trim(&rb, 3) == 5);
	assert(ringbuf_get_size(&rb) == 5);

	/* Trim more than available: buffer becomes empty */
	assert(ringbuf_trim(&rb, 100) == 0);
	assert(ringbuf_is_empty(&rb));

	printf("  trim OK\n");
}

static void test_offset_access(void)
{
	struct ringbuf rb;
	uint8_t buf[16];
	uint8_t in[8] = {10, 11, 12, 13, 14, 15, 16, 17};
	uint8_t out[4];

	assert(ringbuf_init(&rb, buf, sizeof(buf)));
	assert(ringbuf_add_data(&rb, 0, in, sizeof(in)) == sizeof(in));

	/* Read starting from an offset (peek) */
	assert(ringbuf_get_data(&rb, 2, out, sizeof(out), true) == sizeof(out));
	assert(out[0] == 12 && out[1] == 13 && out[2] == 14 && out[3] == 15);
	assert(ringbuf_get_size(&rb) == sizeof(in));

	/* Read with offset + peek=false should not consume either */
	assert(ringbuf_get_data(&rb, 2, out, sizeof(out), false) == sizeof(out));
	assert(ringbuf_get_size(&rb) == sizeof(in));

	/* Write at a non-zero offset does not advance head */
	uint8_t patch[2] = {0xAA, 0xBB};
	size_t before_size = ringbuf_get_size(&rb);
	assert(ringbuf_add_data(&rb, 2, patch, sizeof(patch)) == sizeof(patch));
	assert(ringbuf_get_size(&rb) == before_size);

	printf("  offset access OK\n");
}

int main(void)
{
	test_init();
	test_add_get();
	test_peek();
	test_wraparound();
	test_full();
	test_empty();
	test_partial();
	test_move_head_tail();
	test_trim();
	test_offset_access();

	printf("\nAll ringbuf tests passed.\n");
	return 0;
}
