/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief NS16550 / 16550A UART driver
 *
 * A small, self-contained 16550 driver that plugs into the generic
 * @ref uart_driver_ops abstraction defined in @c <eas/drivers/uart.h>.
 *
 * The driver registers its ISR inside the device.init hook (the ISR
 * receives the device pointer).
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
#include <eas/irq.h>
#include <sys_io.h>

#include "uart_16550_prv.h"

/* ---------------- 16550 register map (byte offsets) ---------------- */

#define REG_RHR 0 /* R:  receive holding                     */
#define REG_THR 0 /* W:  transmit holding                    */
#define REG_DLL 0 /* RW: divisor latch LSB (LCR.DLAB=1)      */
#define REG_IER 1 /* RW: interrupt enable                    */
#define REG_DLM 1 /* RW: divisor latch MSB (LCR.DLAB=1)      */
#define REG_IIR 2 /* R:  interrupt identification            */
#define REG_FCR 2 /* W:  FIFO control                        */
#define REG_LCR 3 /* RW: line control                        */
#define REG_MCR 4 /* RW: modem control                       */
#define REG_LSR 5 /* R:  line status                         */

#define IER_RX_ENABLE (1u << 0)
#define IER_TX_ENABLE (1u << 1)

#define FCR_FIFO_ENABLE (1u << 0)
#define FCR_FIFO_CLEAR  (3u << 1)

#define IIR_NO_INT      (1u << 0) /* 1 = no pending IRQ         */
#define IIR_ID_MASK     0x0eu
#define IIR_ID_RX_DATA  0x04u
#define IIR_ID_RX_TIMO  0x0cu
#define IIR_ID_TX_EMPTY 0x02u

#define LCR_EIGHT_BITS (3u << 0)
#define LCR_BAUD_LATCH (1u << 7)

#define MCR_DTR_RTS 0x03u
#define MCR_OUT2    (1u << 3) /* gate INTR to the IRQ line */

#define LSR_RX_READY (1u << 0)
#define LSR_TX_IDLE  (1u << 5)

/* ---------------- per-instance descriptors ------------------------ */
/* (struct uart_16550_config / uart_16550_data / UART_16550_DEVICE_DEFINE
 * live in uart_16550_prv.h, shared with the DT-generated instance
 * code.) */

/* ---------------- accessors --------------------------------------- */

static inline const struct uart_16550_config *cfg_of(const struct device *dev)
{
	return (const struct uart_16550_config *)dev->config;
}

static inline struct uart_16550_data *data_of(const struct device *dev)
{
	return (struct uart_16550_data *)dev->data;
}

/* ---------------- helpers ----------------------------------------- */

static inline uint8_t rd(const struct device *dev, unsigned reg)
{
	return sys_read8(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint8_t v)
{
	sys_write8(cfg_of(dev)->base + reg, v);
}

/* ---------------- ops --------------------------------------------- */

static void uart_16550_irq_entry(int irq, void *arg);

int uart_16550_device_init(struct device *dev)
{
	const struct uart_16550_config *cfg = cfg_of(dev);
	uint32_t divisor;

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->clk_hz == 0 || cfg->baudrate == 0)
		return -1;

	/* Divisor = clk / (16 * baud); rounded. */
	divisor = (cfg->clk_hz + (8u * cfg->baudrate)) / (16u * cfg->baudrate);
	if (divisor == 0)
		divisor = 1;

	/* Mask all interrupt sources; caller enables what it needs. */
	wr(dev, REG_IER, 0x00);

	/* Program baud rate divisor. */
	wr(dev, REG_LCR, LCR_BAUD_LATCH);
	wr(dev, REG_DLL, (uint8_t)(divisor & 0xff));
	wr(dev, REG_DLM, (uint8_t)((divisor >> 8) & 0xff));

	/* 8N1, exit latch mode. */
	wr(dev, REG_LCR, LCR_EIGHT_BITS);

	/* Enable + clear FIFOs. */
	wr(dev, REG_FCR, FCR_FIFO_ENABLE | FCR_FIFO_CLEAR);

	/* Assert DTR + RTS, and enable OUT2 so INTR reaches the PLIC. */
	wr(dev, REG_MCR, MCR_DTR_RTS | MCR_OUT2);

	dev->state = EAS_DEVICE_STATE_READY;

	/* Register the ISR with the kernel IRQ table if the instance
	 * has an interrupt line.  The handler receives the device
	 * pointer. */
	if (cfg->irq != 0)
		eas_irq_connect(cfg->irq, 1, uart_16550_irq_entry, dev);

	return 0;
}

static void uart_16550_poll_send(const struct device *dev, unsigned char c)
{
	while ((rd(dev, REG_LSR) & LSR_TX_IDLE) == 0)
		;
	wr(dev, REG_THR, (uint8_t)c);
}

static int uart_16550_poll_recv(const struct device *dev, unsigned char *c)
{
	if ((rd(dev, REG_LSR) & LSR_RX_READY) == 0)
		return -1;
	*c = rd(dev, REG_RHR);
	return 0;
}

static int uart_16550_irq_sendbuf(const struct device *dev, const uint8_t *tx, int size)
{
	int i;
	for (i = 0; i < size; i++) {
		if ((rd(dev, REG_LSR) & LSR_TX_IDLE) == 0)
			break;
		wr(dev, REG_THR, tx[i]);
	}
	return i;
}

static int uart_16550_irq_recvbuf(const struct device *dev, uint8_t *rx, int size)
{
	int i;
	for (i = 0; i < size; i++) {
		if ((rd(dev, REG_LSR) & LSR_RX_READY) == 0)
			break;
		rx[i] = rd(dev, REG_RHR);
	}
	return i;
}

static void uart_16550_irq_tx_enable(const struct device *dev, bool enable)
{
	uint8_t ier = rd(dev, REG_IER);
	ier = enable ? (ier | IER_TX_ENABLE) : (ier & ~IER_TX_ENABLE);
	wr(dev, REG_IER, ier);
}

static int uart_16550_irq_tx_ready(const struct device *dev)
{
	return (rd(dev, REG_LSR) & LSR_TX_IDLE) ? 1 : 0;
}

static void uart_16550_irq_rx_enable(const struct device *dev, bool enable)
{
	uint8_t ier = rd(dev, REG_IER);
	ier = enable ? (ier | IER_RX_ENABLE) : (ier & ~IER_RX_ENABLE);
	wr(dev, REG_IER, ier);
}

static int uart_16550_irq_rx_ready(const struct device *dev)
{
	return (rd(dev, REG_LSR) & LSR_RX_READY) ? 1 : 0;
}

static void uart_16550_irq_update(const struct device *dev)
{
	/* IIR read latches the highest-priority pending IRQ; the poll
	 * helpers above already look at LSR directly, so nothing else to
	 * do here beyond clearing the latch. */
	(void)rd(dev, REG_IIR);
}

static int uart_16550_irq_callback_set(const struct device *dev, uart_irq_callback_t cb,
				       void *user_data)
{
	struct uart_16550_data *d = data_of(dev);
	if (d == NULL)
		return -ENOSYS;
	d->cb = cb;
	d->user_data = user_data;
	return 0;
}

/* ---------------- ops table --------------------------------------- */

const struct uart_driver_ops uart_16550_driver_ops = {
	.poll_send = uart_16550_poll_send,
	.poll_recv = uart_16550_poll_recv,
	.irq_sendbuf = uart_16550_irq_sendbuf,
	.irq_recvbuf = uart_16550_irq_recvbuf,
	.irq_tx_enable = uart_16550_irq_tx_enable,
	.irq_tx_ready = uart_16550_irq_tx_ready,
	.irq_rx_enable = uart_16550_irq_rx_enable,
	.irq_rx_ready = uart_16550_irq_rx_ready,
	.irq_update = uart_16550_irq_update,
	.irq_callback_set = uart_16550_irq_callback_set,
};

/* ---------------- IRQ entry --------------------------------------- */

/*
 * Kernel IRQ handler (eas_irq_handler_t signature).  Acks the latched
 * IRQ identity, then forwards to the user callback registered via
 * uart_irq_callback_set().
 */
static void uart_16550_irq_entry(int irq, void *arg)
{
	const struct device *dev = arg;

	(void)irq;
	if (dev == NULL)
		return;

	(void)rd(dev, REG_IIR);

	struct uart_16550_data *d = data_of(dev);
	if (d && d->cb)
		d->cb(dev, d->user_data);
}
