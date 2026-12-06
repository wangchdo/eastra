/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic UART driver API
 *
 * A minimal, Zephyr-inspired UART abstraction sized for the console
 * subsystem.  Drivers publish an ops table (@ref uart_driver_ops) and
 * stash it in @c device.api at build time; consumers speak only to
 * @c struct device.  Two usage tiers are exposed:
 *
 *   - **Polling**   @ref uart_poll_send / @ref uart_poll_recv.
 *     Always available; the fallback when no interrupt path exists.
 *
 *   - **Interrupt-driven (FIFO)**   @ref uart_irq_sendbuf,
 *     @ref uart_irq_recvbuf and the @c uart_irq_* helpers.  A
 *     registered ISR callback is invoked when TX or RX bits fire in
 *     the line-status register.  Optional per driver.
 *
 * All wrappers are header-inline so that no library needs to link
 * against a driver library just to call through an ops table; missing
 * ops return @c -ENOSYS so callers can probe for capability.
 */

#ifndef EAS_DRIVERS_UART_H
#define EAS_DRIVERS_UART_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Interrupt callback signature. */
typedef void (*uart_irq_callback_t)(const struct device *dev, void *user_data);

/**
 * Driver ops table.  All members except @c poll_send are optional; the
 * generic wrappers return @c -ENOSYS when a hook is @c NULL.
 */
struct uart_driver_ops {
	/** Blocking one-byte write. */
	void (*poll_send)(const struct device *dev, unsigned char c);

	/** Non-blocking one-byte read.  Returns 0 on success, -1 if empty. */
	int (*poll_recv)(const struct device *dev, unsigned char *c);

	/* ---- interrupt driven ---- */
	int (*irq_sendbuf)(const struct device *dev, const uint8_t *tx, int size);
	int (*irq_recvbuf)(const struct device *dev, uint8_t *rx, int size);

	void (*irq_tx_enable)(const struct device *dev, bool enable);
	int (*irq_tx_ready)(const struct device *dev);

	void (*irq_rx_enable)(const struct device *dev, bool enable);
	int (*irq_rx_ready)(const struct device *dev);

	void (*irq_update)(const struct device *dev);

	int (*irq_callback_set)(const struct device *dev, uart_irq_callback_t cb, void *user_data);

	/* ---- DMA-driven TX (optional) ---- */

	/**
	 * @brief Stream a buffer out through the DMA controller and
	 *        stream the instance's devicetree node declares.
	 *
	 * Arms the stream and returns immediately; completion is
	 * asynchronous (poll the DMA driver's dma_get_status() on the
	 * wired stream, or wire a completion callback from there).
	 * While active the transmitter belongs to DMA -- polling or
	 * IRQ TX on the same instance must wait for
	 * @ref uart_tx_dma_stop.
	 */
	int (*tx_dma_start)(const struct device *dev, const void *buf, size_t len);

	/** @brief Stop the DMA TX stream and hand the transmitter
	 *         back to polling mode. */
	int (*tx_dma_stop)(const struct device *dev);

	/**
	 * @brief Drain bytes captured by the circular RX DMA stream
	 *        (optional; instances without RX DMA wiring return
	 *        @c -ENOSYS).
	 *
	 * @param buf Destination for the newly captured bytes.
	 * @param size Buffer capacity.
	 * @return The byte count drained (0 when nothing new), or a
	 *         negative errno.
	 */
	int (*rx_dma_poll)(const struct device *dev, uint8_t *buf, int size);
};

/**
 * @brief Fetch the UART ops table attached to a device.
 *
 * Returns @c NULL when @p dev is @c NULL or has no ops installed.
 */
static inline const struct uart_driver_ops *uart_ops(const struct device *dev)
{
	return dev ? (const struct uart_driver_ops *)dev->api : NULL;
}

/* ------------------------------------------------------------------ *
 *  Polling API (always available)
 * ------------------------------------------------------------------ */

/**
 * @brief Write a single byte, blocking until the TX holding register
 *        is empty.
 */
static inline void uart_poll_send(const struct device *dev, unsigned char c)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops && ops->poll_send)
		ops->poll_send(dev, c);
}

/**
 * @brief Try to read a byte without blocking.
 * @return 0 if a byte was stored in @p c, -1 if the RX FIFO was empty,
 *         -ENOSYS if the driver does not support polled input.
 */
static inline int uart_poll_recv(const struct device *dev, unsigned char *c)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops == NULL || ops->poll_recv == NULL)
		return -ENOSYS;
	return ops->poll_recv(dev, c);
}

/* ------------------------------------------------------------------ *
 *  Interrupt-driven / FIFO API (optional)
 * ------------------------------------------------------------------ */

/**
 * @brief Feed bytes to the TX FIFO.
 * @return Number of bytes actually written, or -ENOSYS if unsupported.
 */
static inline int uart_irq_sendbuf(const struct device *dev, const uint8_t *tx, int size)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops == NULL || ops->irq_sendbuf == NULL)
		return -ENOSYS;
	return ops->irq_sendbuf(dev, tx, size);
}

/**
 * @brief Drain bytes from the RX FIFO.
 * @return Number of bytes actually read, or -ENOSYS if unsupported.
 */
static inline int uart_irq_recvbuf(const struct device *dev, uint8_t *rx, int size)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops == NULL || ops->irq_recvbuf == NULL)
		return -ENOSYS;
	return ops->irq_recvbuf(dev, rx, size);
}

/**
 * @brief Gate the TX interrupt at the device.
 */
static inline void uart_irq_tx_enable(const struct device *dev, bool enable)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops && ops->irq_tx_enable)
		ops->irq_tx_enable(dev, enable);
}

/**
 * @brief Test whether the TX holding register is empty.
 * @return 1 if ready, 0 if not, -ENOSYS if unsupported.
 */
static inline int uart_irq_tx_ready(const struct device *dev)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops == NULL || ops->irq_tx_ready == NULL)
		return -ENOSYS;
	return ops->irq_tx_ready(dev);
}

/**
 * @brief Gate the RX interrupt at the device.
 */
static inline void uart_irq_rx_enable(const struct device *dev, bool enable)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops && ops->irq_rx_enable)
		ops->irq_rx_enable(dev, enable);
}

/**
 * @brief Test whether the RX FIFO has data.
 * @return 1 if ready, 0 if not, -ENOSYS if unsupported.
 */
static inline int uart_irq_rx_ready(const struct device *dev)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops == NULL || ops->irq_rx_ready == NULL)
		return -ENOSYS;
	return ops->irq_rx_ready(dev);
}

/**
 * @brief Ack / latch the pending IRQ status at the device.
 */
static inline void uart_irq_update(const struct device *dev)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops && ops->irq_update)
		ops->irq_update(dev);
}

/**
 * @brief Register a callback invoked from the UART ISR.
 * @return 0 on success, -ENOSYS if unsupported.
 */
static inline int uart_irq_callback_set(const struct device *dev, uart_irq_callback_t cb,
					void *user_data)
{
	const struct uart_driver_ops *ops = uart_ops(dev);
	if (ops == NULL || ops->irq_callback_set == NULL)
		return -ENOSYS;
	return ops->irq_callback_set(dev, cb, user_data);
}

/**
 * @brief Stream a buffer out via DMA (see @ref uart_driver_ops).
 * @return 0 on success, -ENOSYS when the instance has no DMA wiring.
 */
static inline int uart_tx_dma_start(const struct device *dev, const void *buf, size_t len)
{
	const struct uart_driver_ops *ops = uart_ops(dev);

	if (ops == NULL || ops->tx_dma_start == NULL)
		return -ENOSYS;
	return ops->tx_dma_start(dev, buf, len);
}

/** @brief Stop the DMA TX stream (see @ref uart_driver_ops). */
static inline int uart_tx_dma_stop(const struct device *dev)
{
	const struct uart_driver_ops *ops = uart_ops(dev);

	if (ops == NULL || ops->tx_dma_stop == NULL)
		return -ENOSYS;
	return ops->tx_dma_stop(dev);
}

/** @brief Drain the circular RX DMA capture buffer (see @ref
 *         uart_driver_ops).  @return the byte count (0 = nothing
 *         new) or a negative errno. */
static inline int uart_rx_dma_poll(const struct device *dev, uint8_t *buf, int size)
{
	const struct uart_driver_ops *ops = uart_ops(dev);

	if (ops == NULL || ops->rx_dma_poll == NULL)
		return -ENOSYS;
	return ops->rx_dma_poll(dev, buf, size);
}

/* ------------------------------------------------------------------ *
 *  Console selection (early output path)
 * ------------------------------------------------------------------ */

/**
 * @brief Select the UART device used by arch_putc().
 *
 * Generic layer counterpart of the boot console: the board picks a
 * device (any UART driver instance) right after bring-up so early
 * printk/trap output has somewhere to go.  Passing NULL disables
 * console output.
 */
void uart_console_set(const struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_UART_H */
