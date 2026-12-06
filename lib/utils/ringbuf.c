/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#include <eas/sys/ringbuf.h>
#include <string.h>

#define RING_BUF_MIN(a, b) ((a) < (b) ? (a) : (b))

bool ringbuf_init(struct ringbuf *ringbuf, void *buffer, size_t size)
{
	if (ringbuf == NULL || buffer == NULL || size < 2)
		return false;

	ringbuf->head = 0;
	ringbuf->tail = 0;
	ringbuf->size = size;
	ringbuf->buffer = buffer;
	return true;
}

size_t ringbuf_get_size(const struct ringbuf *ringbuf)
{
	if (ringbuf == NULL || ringbuf->size < 2)
		return 0;

	if (ringbuf->head >= ringbuf->tail)
		return ringbuf->head - ringbuf->tail;

	return ringbuf->size - ringbuf->tail + ringbuf->head;
}

size_t ringbuf_get_space(const struct ringbuf *ringbuf)
{
	if (ringbuf == NULL || ringbuf->size < 2)
		return 0;

	return ringbuf->size - ringbuf_get_size(ringbuf) - 1;
}

bool ringbuf_is_full(const struct ringbuf *ringbuf)
{
	return ringbuf_get_space(ringbuf) == 0;
}

bool ringbuf_is_empty(const struct ringbuf *ringbuf)
{
	return ringbuf_get_size(ringbuf) == 0;
}

void ringbuf_move_tail(struct ringbuf *ringbuf, size_t size)
{
	if (ringbuf == NULL || size > ringbuf_get_size(ringbuf))
		return;

	ringbuf->tail = (ringbuf->tail + size) % ringbuf->size;
}

void ringbuf_move_head(struct ringbuf *ringbuf, size_t size)
{
	if (ringbuf == NULL || size > ringbuf_get_space(ringbuf))
		return;

	ringbuf->head = (ringbuf->head + size) % ringbuf->size;
}

bool ringbuf_is_less_or_equal(const struct ringbuf *ringbuf, size_t left, size_t right)
{
	if (ringbuf == NULL || ringbuf->size < 2 || left >= ringbuf->size || right >= ringbuf->size)
		return false;

	size_t left_offset = (left + ringbuf->size - ringbuf->tail) % ringbuf->size;
	size_t right_offset = (right + ringbuf->size - ringbuf->tail) % ringbuf->size;
	return left_offset <= right_offset;
}

size_t ringbuf_add_data(struct ringbuf *ringbuf, size_t offset, const void *data, size_t size)
{
	if (ringbuf == NULL || data == NULL || ringbuf->size < 2)
		return 0;

	size_t space = ringbuf_get_space(ringbuf);
	if (offset >= space)
		return 0;

	size_t count = RING_BUF_MIN(size, space - offset);
	size_t head = (ringbuf->head + offset) % ringbuf->size;
	size_t first = RING_BUF_MIN(ringbuf->size - head, count);

	memcpy(&ringbuf->buffer[head], data, first);
	if (count > first)
		memcpy(ringbuf->buffer, (const uint8_t *)data + first, count - first);

	if (offset == 0)
		ringbuf->head = (ringbuf->head + count) % ringbuf->size;

	return count;
}

size_t ringbuf_get_data(struct ringbuf *ringbuf, size_t offset, void *data, size_t size, bool peek)
{
	if (ringbuf == NULL || data == NULL || ringbuf->size < 2)
		return 0;

	size_t used = ringbuf_get_size(ringbuf);
	if (offset >= used)
		return 0;

	size_t count = RING_BUF_MIN(size, used - offset);
	size_t tail = (ringbuf->tail + offset) % ringbuf->size;
	size_t first = RING_BUF_MIN(ringbuf->size - tail, count);

	memcpy(data, &ringbuf->buffer[tail], first);
	if (count > first)
		memcpy((uint8_t *)data + first, ringbuf->buffer, count - first);

	if (offset == 0 && !peek)
		ringbuf->tail = (ringbuf->tail + count) % ringbuf->size;

	return count;
}

size_t ringbuf_trim(struct ringbuf *ringbuf, size_t size)
{
	if (ringbuf == NULL || ringbuf->size < 2)
		return 0;

	size_t used = ringbuf_get_size(ringbuf);
	if (size >= used) {
		ringbuf->head = ringbuf->tail;
		return 0;
	}

	ringbuf->head = (ringbuf->head + ringbuf->size - size) % ringbuf->size;
	return used - size;
}
