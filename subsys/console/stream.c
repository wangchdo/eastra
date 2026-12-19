/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Interrupt-driven UART stream (TTY-style FIFO console)
 *
 * Wraps a @ref uart_device with software TX and RX ring buffers plus a
 * pair of semaphores so callers can do blocking byte-stream I/O while
 * the driver interrupt path shovels bytes in and out of the hardware
 * FIFO.
 *
 * Data flow:
 *
 *   stream_write() -> tx_ringbuf -> UART TX IRQ -> line
 *   line -> UART RX IRQ -> rx_ringbuf -> stream_read()
 *
 * The TX semaphore signals "TX ring has space"; the RX semaphore
 * signals "RX ring has data".  All ring-buffer access happens with
 * arch_irq_lock() held so ISR and thread contexts can share state
 * without a full mutex.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include <eas/arch.h>
#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/uart.h>
#include <eas/semaphore.h>
#include <eas/stream.h>
#include <eas/sys/ringbuf.h>
#include <eas/thread.h>

/* Semaphores act as edge-triggered "wake" events.  A large limit lets
 * multiple give()s from the ISR coalesce without hitting the limit. */
#define STREAM_SEM_LIMIT ((unsigned int)-1)

/* Small stack buffer used to shuttle bytes between the ring buffer and
 * the UART FIFO from the ISR path.  Sized to comfortably absorb one
 * NS16550 FIFO burst without heap use. */
#define STREAM_ISR_CHUNK 32

static void stream_tx_drain(struct uart_stream *stream)
{
	const struct device *dev = stream->uart_dev;
	uint8_t chunk[STREAM_ISR_CHUNK];

	for (;;) {
		size_t got = ringbuf_get_data(&stream->tx_ringbuf, 0, chunk, sizeof(chunk), true);
		if (got == 0) {
			uart_irq_tx_enable(dev, false);
			return;
		}

		int sent = uart_irq_sendbuf(dev, chunk, (int)got);
		if (sent <= 0)
			return;

		ringbuf_move_tail(&stream->tx_ringbuf, (size_t)sent);

		/* Wake any writer waiting on TX ring space. */
		eas_sem_give(&stream->tx_sem);

		if ((size_t)sent < got)
			return;
	}
}

static void stream_rx_fill(struct uart_stream *stream)
{
	const struct device *dev = stream->uart_dev;
	uint8_t chunk[STREAM_ISR_CHUNK];
	bool notify = false;

	while (uart_irq_rx_ready(dev) > 0) {
		int got = uart_irq_recvbuf(dev, chunk, (int)sizeof(chunk));
		if (got <= 0)
			break;

		size_t stored = ringbuf_add_data(&stream->rx_ringbuf, 0, chunk, (size_t)got);
		notify = notify || (stored > 0);

		/* If the ring is full, drop the tail of this burst on the
		 * floor -- the alternative is stalling with the IRQ asserted,
		 * which would live-lock the ISR. */
		if (stored < (size_t)got)
			break;
	}

	if (notify)
		eas_sem_give(&stream->rx_sem);
}

static void stream_isr(const struct device *dev, void *user_data)
{
	struct uart_stream *stream = user_data;
	if (stream == NULL)
		return;

	uart_irq_update(dev);

	if (uart_irq_tx_ready(dev) > 0)
		stream_tx_drain(stream);

	if (uart_irq_rx_ready(dev) > 0)
		stream_rx_fill(stream);
}

int stream_init(struct uart_stream *stream, const struct device *uart_dev)
{
	if (stream == NULL || uart_dev == NULL)
		return -EINVAL;

	memset(stream, 0, sizeof(*stream));
	stream->uart_dev = uart_dev;

	int ret = eas_sem_init(&stream->tx_sem, 0, STREAM_SEM_LIMIT);
	if (ret != 0)
		return ret;

	ret = eas_sem_init(&stream->rx_sem, 0, STREAM_SEM_LIMIT);
	if (ret != 0)
		return ret;

	ret = uart_irq_callback_set(uart_dev, stream_isr, stream);
	if (ret != 0 && ret != -ENOSYS)
		return ret;

#ifndef CONFIG_CONSOLE_RX_POLL
	uart_irq_rx_enable(uart_dev, true);
#endif
	return 0;
}

int stream_set_txbuf(struct uart_stream *stream, void *buf, size_t size)
{
	if (stream == NULL || buf == NULL || size < 2)
		return -EINVAL;

	unsigned int key = arch_irq_lock();
	bool ok = ringbuf_init(&stream->tx_ringbuf, buf, size);
	arch_irq_restore(key);

	return ok ? 0 : -EINVAL;
}

int stream_set_rxbuf(struct uart_stream *stream, void *buf, size_t size)
{
	if (stream == NULL || buf == NULL || size < 2)
		return -EINVAL;

	unsigned int key = arch_irq_lock();
	bool ok = ringbuf_init(&stream->rx_ringbuf, buf, size);
	arch_irq_restore(key);

	return ok ? 0 : -EINVAL;
}

ssize_t stream_write(struct uart_stream *stream, const void *buf, size_t size)
{
	if (stream == NULL || buf == NULL)
		return -EINVAL;
	if (size == 0)
		return 0;
	if (stream->tx_ringbuf.buffer == NULL)
		return -EINVAL;

	/* Poll-only UARTs have no TX interrupt to drain the ring. Use their
	 * mandatory polling operation instead of blocking on a full ring. */
	const struct uart_driver_ops *ops = uart_ops(stream->uart_dev);
	if (ops == NULL || ops->poll_send == NULL)
		return -ENODEV;
	if (ops->irq_sendbuf == NULL || ops->irq_tx_enable == NULL) {
		const uint8_t *bytes = buf;

		for (size_t i = 0; i < size; i++)
			uart_poll_send(stream->uart_dev, bytes[i]);
		return (ssize_t)size;
	}

	const uint8_t *p = buf;
	size_t remaining = size;

	while (remaining > 0) {
		unsigned int key = arch_irq_lock();
		size_t added = ringbuf_add_data(&stream->tx_ringbuf, 0, p, remaining);
		arch_irq_restore(key);

		if (added > 0) {
			p += added;
			remaining -= added;
			uart_irq_tx_enable(stream->uart_dev, true);
			continue;
		}

		/* Ring is full; block until the ISR drains some bytes. */
		int ret = eas_sem_take(&stream->tx_sem, EAS_SEM_WAIT_FOREVER);
		if (ret != 0)
			return (ssize_t)(size - remaining);
	}

	return (ssize_t)size;
}

ssize_t stream_read(struct uart_stream *stream, void *buf, size_t size)
{
	if (stream == NULL || buf == NULL)
		return -EINVAL;
	if (size == 0)
		return 0;
	if (stream->rx_ringbuf.buffer == NULL)
		return -EINVAL;

	uint8_t *p = buf;
	size_t got_total = 0;

	while (got_total == 0) {
		unsigned int key = arch_irq_lock();
		size_t got = ringbuf_get_data(&stream->rx_ringbuf, 0, p, size, false);
		arch_irq_restore(key);

		if (got > 0) {
			got_total = got;
			break;
		}

#ifdef CONFIG_CONSOLE_RX_POLL
		/* Polled reception (CONFIG_CONSOLE_RX_POLL): there is
		 * no RX interrupt to fill the ring, so the reader
		 * drains the receiver itself.  A circular RX DMA
		 * stream (when wired) has already captured every byte
		 * in hardware -- draining has no deadline; otherwise
		 * the receiver register is sampled directly, which
		 * only keeps up with isolated keystrokes (back-to-back
		 * bytes overrun in one byte time). */
		uint8_t chunk[STREAM_ISR_CHUNK];
		int drained = uart_rx_dma_poll(stream->uart_dev, chunk, (int)sizeof(chunk));

		if (drained > 0) {
			key = arch_irq_lock();
			(void)ringbuf_add_data(&stream->rx_ringbuf, 0, chunk, (size_t)drained);
			arch_irq_restore(key);
			continue;
		}
		if (drained != -ENOSYS) {
			eas_thread_sleep(1);
			continue;
		}

		uint8_t c;

		if (uart_poll_recv(stream->uart_dev, &c) == 0) {
			key = arch_irq_lock();
			(void)ringbuf_add_data(&stream->rx_ringbuf, 0, &c, 1);
			arch_irq_restore(key);
			continue;
		}
		eas_thread_sleep(1);
#else
		int ret = eas_sem_take(&stream->rx_sem, EAS_SEM_WAIT_FOREVER);
		if (ret != 0)
			return -EIO;
#endif
	}

	return (ssize_t)got_total;
}
