/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_SYS_RINGBUF_H
#define EAS_SYS_RINGBUF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

struct ringbuf {
	size_t head;
	size_t tail;
	size_t size;
	uint8_t *buffer;
};

bool ringbuf_init(struct ringbuf *ringbuf, void *buffer, size_t size);

size_t ringbuf_get_size(const struct ringbuf *ringbuf);

size_t ringbuf_get_space(const struct ringbuf *ringbuf);

bool ringbuf_is_full(const struct ringbuf *ringbuf);

bool ringbuf_is_empty(const struct ringbuf *ringbuf);

void ringbuf_move_tail(struct ringbuf *ringbuf, size_t size);

void ringbuf_move_head(struct ringbuf *ringbuf, size_t size);

bool ringbuf_is_less_or_equal(const struct ringbuf *ringbuf, size_t left, size_t right);

size_t ringbuf_add_data(struct ringbuf *ringbuf, size_t offset, const void *data, size_t size);

size_t ringbuf_get_data(struct ringbuf *ringbuf, size_t offset, void *data, size_t size, bool peek);

size_t ringbuf_trim(struct ringbuf *ringbuf, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* EAS_SYS_RINGBUF_H */
