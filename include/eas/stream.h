/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_STREAM_H
#define EAS_STREAM_H

#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>
#include <eas/semaphore.h>
#include <eas/sys/ringbuf.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef _SSIZE_T_DEFINED
#define _SSIZE_T_DEFINED
typedef intptr_t ssize_t;
#endif

struct uart_stream {
	const struct device *uart_dev;

	struct eas_sem tx_sem;
	struct ringbuf tx_ringbuf;

	struct eas_sem rx_sem;
	struct ringbuf rx_ringbuf;
};

int stream_init(struct uart_stream *stream, const struct device *uart_dev);

ssize_t stream_write(struct uart_stream *stream, const void *buf, size_t size);

ssize_t stream_read(struct uart_stream *stream, void *buf, size_t size);

int stream_set_txbuf(struct uart_stream *stream, void *buf, size_t size);

int stream_set_rxbuf(struct uart_stream *stream, void *buf, size_t size);

#ifdef __cplusplus
}
#endif

#endif /* EAS_STREAM_H */
