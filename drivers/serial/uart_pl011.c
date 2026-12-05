/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM PL011 UART driver
 *
 * A small, self-contained PL011 (PrimeCell, ARM DDI 0183) driver that
 * plugs into the generic @ref uart_driver_ops abstraction defined in
 * @c <eas/drivers/uart.h>.
 *
 * The driver registers its ISR inside the device.init hook (the ISR
 * receives the device pointer).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/arch.h>
#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/uart.h>
#include <eas/irq.h>
#include <sys_io.h>

#include "uart_pl011_prv.h"

/* ---------------- PL011 register map (byte offsets) ---------------- */

#define REG_DR    0x000 /* RW: data                              */
#define REG_FR    0x018 /* R:  flag                              */
#define REG_IBRD  0x024 /* RW: integer baud divisor              */
#define REG_FBRD  0x028 /* RW: fractional baud divisor           */
#define REG_LCR_H 0x02c /* RW: line control                      */
#define REG_CR    0x030 /* RW: control                           */
#define REG_IMSC  0x038 /* RW: interrupt mask set                */
#define REG_MIS   0x040 /* R:  masked interrupt status           */
#define REG_ICR   0x044 /* W:  interrupt clear                   */

#define FR_TXFF (1u << 5) /* TX FIFO full                          */
#define FR_RXFE (1u << 4) /* RX FIFO empty                         */

#define LCR_H_FEN   (1u << 4) /* enable FIFOs                     */
#define LCR_H_8BITS (3u << 5) /* 8 data bits                      */

#define CR_UARTEN (1u << 0) /* UART enable                         */
#define CR_TXE    (1u << 8) /* TX enable                            */
#define CR_RXE    (1u << 9) /* RX enable                            */

#define IMSC_TX (1u << 5) /* TX interrupt                          */
#define IMSC_RX (1u << 4) /* RX interrupt                          */
#define IMSC_RT (1u << 6) /* receive timeout interrupt             */

#define MIS_TX (1u << 5)
#define MIS_RX (1u << 4)
#define MIS_RT (1u << 6)

/* RX FIFO depth of the PL011 with FIFOs enabled (and then some, in
 * case a previous owner left the line flowing). */
#define PL011_RX_FLUSH_MAX 32u

/* ---------------- accessors --------------------------------------- */

static inline const struct uart_pl011_config *cfg_of(const struct device *dev)
{
	return (const struct uart_pl011_config *)dev->config;
}

static inline struct uart_pl011_data *data_of(const struct device *dev)
{
	return (struct uart_pl011_data *)dev->data;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

/* ---------------- ops --------------------------------------------- */

static void uart_pl011_irq_entry(int irq, void *arg);

int uart_pl011_device_init(struct device *dev)
{
	const struct uart_pl011_config *cfg = cfg_of(dev);
	uint64_t divisor;

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->clk_hz == 0 || cfg->baudrate == 0)
		return -1;

	/* Baud divisor = clk / (16 * baud), as the PL011 wants it: a
	 * 6-bit fractional fixed-point value whose integer part goes to
	 * IBRD and whose fraction (in 1/64) goes to FBRD, rounded to
	 * nearest.  48 MHz / 115200 is 26 + 3/64, for example.
	 *
	 * QEMU's PL011 model ignores the baud rate entirely, so this
	 * arithmetic is only ever checked on real silicon -- where it
	 * is the difference between text and line noise. */
	divisor =
		((uint64_t)cfg->clk_hz * 64u + (16u * cfg->baudrate) / 2u) / (16u * cfg->baudrate);
	if (divisor < 64u)
		divisor = 64u; /* IBRD must stay >= 1 */

	/* Disable while programming. */
	wr(dev, REG_CR, 0);

	/* Program baud rate divisor (IBRD = integer, FBRD = fractional);
	 * LCR_H afterwards, as the PL011 latches the divisors on a
	 * LCR_H write. */
	wr(dev, REG_IBRD, (uint32_t)(divisor >> 6));
	wr(dev, REG_FBRD, (uint32_t)divisor & 0x3Fu);

	/* 8N1, enable FIFOs. */
	wr(dev, REG_LCR_H, LCR_H_FEN | LCR_H_8BITS);

	/* Mask all interrupt sources; caller enables what it needs. */
	wr(dev, REG_IMSC, 0);

	/* Clear pending interrupts. */
	wr(dev, REG_ICR, 0x7FF);

	/* Enable the UART, TX and RX. */
	wr(dev, REG_CR, CR_UARTEN | CR_TXE | CR_RXE);

	/* Drop whatever a previous owner of the UART (a boot firmware
	 * using it as its console) left in the RX FIFO, so it does not
	 * surface as phantom keystrokes, and retire the interrupt that
	 * raised.  Bounded: a line that keeps receiving cannot hold the
	 * boot here. */
	for (uint32_t n = 0; n < PL011_RX_FLUSH_MAX && !(rd(dev, REG_FR) & FR_RXFE); n++)
		(void)rd(dev, REG_DR);
	wr(dev, REG_ICR, 0x7FF);

	dev->state = EAS_DEVICE_STATE_READY;

	/* Register the ISR with the kernel IRQ table if the instance
	 * has an interrupt line.  The handler receives the device
	 * pointer. */
	if (cfg->irq != 0)
		eas_irq_connect(cfg->irq, 1, uart_pl011_irq_entry, dev);

	return 0;
}

static void uart_pl011_poll_send(const struct device *dev, unsigned char c)
{
	while (rd(dev, REG_FR) & FR_TXFF)
		;
	wr(dev, REG_DR, c);
}

static int uart_pl011_poll_recv(const struct device *dev, unsigned char *c)
{
	if (rd(dev, REG_FR) & FR_RXFE)
		return -1;
	*c = (unsigned char)rd(dev, REG_DR);
	return 0;
}

static int uart_pl011_irq_sendbuf(const struct device *dev, const uint8_t *tx, int size)
{
	int i;
	for (i = 0; i < size; i++) {
		if (rd(dev, REG_FR) & FR_TXFF)
			break;
		wr(dev, REG_DR, tx[i]);
	}
	return i;
}

static int uart_pl011_irq_recvbuf(const struct device *dev, uint8_t *rx, int size)
{
	int i;
	for (i = 0; i < size; i++) {
		if (rd(dev, REG_FR) & FR_RXFE)
			break;
		rx[i] = (uint8_t)rd(dev, REG_DR);
	}
	return i;
}

static void uart_pl011_irq_tx_enable(const struct device *dev, bool enable)
{
	uint32_t imsc = rd(dev, REG_IMSC);
	imsc = enable ? (imsc | IMSC_TX) : (imsc & ~IMSC_TX);
	wr(dev, REG_IMSC, imsc);
}

static int uart_pl011_irq_tx_ready(const struct device *dev)
{
	return (rd(dev, REG_FR) & FR_TXFF) ? 0 : 1;
}

static void uart_pl011_irq_rx_enable(const struct device *dev, bool enable)
{
	uint32_t imsc = rd(dev, REG_IMSC);
	uint32_t mask = IMSC_RX | IMSC_RT;
	imsc = enable ? (imsc | mask) : (imsc & ~mask);
	wr(dev, REG_IMSC, imsc);
}

static int uart_pl011_irq_rx_ready(const struct device *dev)
{
	return (rd(dev, REG_FR) & FR_RXFE) ? 0 : 1;
}

static void uart_pl011_irq_update(const struct device *dev)
{
	/* Read MIS to latch the current interrupt status; the actual
	 * clear happens in the ISR entry after the callback has
	 * processed the data (see uart_pl011_irq_entry). */
	(void)rd(dev, REG_MIS);
}

static int uart_pl011_irq_callback_set(const struct device *dev, uart_irq_callback_t cb,
				       void *user_data)
{
	struct uart_pl011_data *d = data_of(dev);
	if (d == NULL)
		return -ENOSYS;
	d->cb = cb;
	d->user_data = user_data;
	return 0;
}

/* ---------------- ops table --------------------------------------- */

const struct uart_driver_ops uart_pl011_driver_ops = {
	.poll_send = uart_pl011_poll_send,
	.poll_recv = uart_pl011_poll_recv,
	.irq_sendbuf = uart_pl011_irq_sendbuf,
	.irq_recvbuf = uart_pl011_irq_recvbuf,
	.irq_tx_enable = uart_pl011_irq_tx_enable,
	.irq_tx_ready = uart_pl011_irq_tx_ready,
	.irq_rx_enable = uart_pl011_irq_rx_enable,
	.irq_rx_ready = uart_pl011_irq_rx_ready,
	.irq_update = uart_pl011_irq_update,
	.irq_callback_set = uart_pl011_irq_callback_set,
};

/* ---------------- IRQ entry --------------------------------------- */

static void uart_pl011_irq_entry(int irq, void *arg)
{
	const struct device *dev = arg;

	(void)irq;
	if (dev == NULL)
		return;

	struct uart_pl011_data *d = data_of(dev);
	if (d && d->cb)
		d->cb(dev, d->user_data);

	/* Clear pending interrupts after the callback has drained the
	 * FIFOs.  Doing it here (rather than at entry) avoids clearing
	 * a still-active level before the data is consumed, which would
	 * cause the GIC to re-deliver and re-enter the ISR in a tight
	 * loop on QEMU's PL011 model. */
	wr(dev, REG_ICR, 0x7FF);
}
