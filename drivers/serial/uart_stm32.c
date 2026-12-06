/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 USART driver
 *
 * A small, self-contained driver for the STM32 USART block (L4/F4
 * generation: CR1/ISR/RDR/TDR register set) that plugs into the
 * generic @ref uart_driver_ops abstraction defined in
 * @c <eas/drivers/uart.h>.
 *
 * The peripheral clock (RCC) and the pin mux belong to board-level
 * bring-up and must already be running when the device.init hook
 * programs the line -- QEMU's RCC model gates the USART behind its
 * enable bit exactly like the silicon does.
 *
 * The driver registers its ISR inside the device.init hook (the ISR
 * receives the device pointer).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/arch.h>
#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/dma.h>
#include <eas/drivers/uart.h>
#include <eas/irq.h>
#include <sys_io.h>
#include "uart_stm32_prv.h"

/* ---------------- bits --------------------------------------------- */
/* CR1 bits (UE differs per generation: see the layout tables)      */
#define CR1_UE     (1u << 0) /* usart enable (F4/L4)                  */
#define CR1_RE     (1u << 2) /* receiver enable                       */
#define CR1_TE     (1u << 3) /* transmitter enable                    */
#define CR1_RXNEIE (1u << 5) /* rx-not-empty interrupt enable        */
#define CR1_TXEIE  (1u << 7) /* tx-empty interrupt enable             */

/* Status bits: ISR on F4, SR on F1 -- same positions. */
#define ISR_PE   (1u << 0) /* parity error                             */
#define ISR_FE   (1u << 1) /* framing error                            */
#define ISR_ORE  (1u << 3) /* overrun                                  */
#define ISR_RXNE (1u << 5) /* rx data register not empty             */
#define ISR_TC   (1u << 6) /* transmission complete                   */
#define ISR_TXE  (1u << 7) /* tx data register empty                   */

/* ---------------- register layouts -------------------------------- */
/* Two generations share the peripheral: the F4/L4 block (CR1 at
 * 0x00, BRR at 0x0C, ISR/ICR/RDR/TDR at 0x1C/0x20/0x24/0x28) and
 * the F1-era block (SR/DR at 0x00/0x04, BRR at 0x08, CR1 at 0x0C).
 * Status bits and the TE/RE/RXNEIE/TXEIE CR1 bits sit at the same
 * positions in both; only UE moves (bit 0 -> bit 13) and the error
 * flags change their clear path (ICR write vs the SR+DR read
 * sequence).  Some F407-compatible aftermarket parts expose the F1
 * layout, so the generation is selected per instance.
 */

struct uart_stm32_layout {
	uint8_t cr1;    /* control 1 offset                            */
	uint8_t cr2;    /* control 2 offset                            */
	uint8_t cr3;    /* control 3 offset                            */
	uint8_t brr;    /* baud rate offset                            */
	uint8_t status; /* status offset (ISR on F4, SR on F1)         */
	uint8_t icr;    /* flag-clear offset (0: none, read sequence)  */
	uint8_t rdr;    /* receive data offset                         */
	uint8_t tdr;    /* transmit data offset                        */
	uint32_t ue;    /* CR1 UE bit mask                             */
};

/* Register offsets, F4/L4 generation (byte). */
#define F4_REG_CR1 0x00 /* RW: control 1                          */
#define F4_REG_CR2 0x04 /* RW: control 2                          */
#define F4_REG_CR3 0x08 /* RW: control 3                          */
#define F4_REG_BRR 0x0C /* RW: baud rate                          */
#define F4_REG_ISR 0x1C /* R:  interrupt & status                 */
#define F4_REG_ICR 0x20 /* W:  interrupt flag clear               */
#define F4_REG_RDR 0x24 /* R:  receive data                       */
#define F4_REG_TDR 0x28 /* W:  transmit data                      */

/* Register offsets, F1 generation (byte): the SR/DR pair, BRR before
 * the control registers, no ICR -- RDR and TDR share the DR. */
#define F1_REG_SR  0x00 /* RW: status (clear via SR+DR read)      */
#define F1_REG_DR  0x04 /* RW: data (RX and TX)                   */
#define F1_REG_BRR 0x08 /* RW: baud rate                          */
#define F1_REG_CR1 0x0C /* RW: control 1                          */
#define F1_REG_CR2 0x10 /* RW: control 2                          */
#define F1_REG_CR3 0x14 /* RW: control 3                          */

/* CR1_UE above covers the F4 generation; on F1 it moves to bit 13. */
#define F1_CR1_UE (1u << 13)

static const struct uart_stm32_layout uart_stm32_layout_f4 = {
	.cr1 = F4_REG_CR1,
	.cr2 = F4_REG_CR2,
	.cr3 = F4_REG_CR3,
	.brr = F4_REG_BRR,
	.status = F4_REG_ISR,
	.icr = F4_REG_ICR,
	.rdr = F4_REG_RDR,
	.tdr = F4_REG_TDR,
	.ue = CR1_UE,
};

static const struct uart_stm32_layout uart_stm32_layout_f1 = {
	.cr1 = F1_REG_CR1,
	.cr2 = F1_REG_CR2,
	.cr3 = F1_REG_CR3,
	.brr = F1_REG_BRR,
	.status = F1_REG_SR,
	.icr = 0,
	.rdr = F1_REG_DR,
	.tdr = F1_REG_DR,
	.ue = F1_CR1_UE,
};

/* ---------------- accessors --------------------------------------- */

static inline const struct uart_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct uart_stm32_config *)dev->config;
}

static inline struct uart_stm32_data *data_of(const struct device *dev)
{
	return (struct uart_stm32_data *)dev->data;
}

static inline const struct uart_stm32_layout *layout_of(const struct device *dev)
{
	return cfg_of(dev)->legacy ? &uart_stm32_layout_f1 : &uart_stm32_layout_f4;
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

static void uart_stm32_irq_entry(int irq, void *arg);

int uart_stm32_device_init(struct device *dev)
{
	const struct uart_stm32_config *cfg = cfg_of(dev);
	const struct uart_stm32_layout *lay = layout_of(dev);
	uint32_t brr;

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->clk_hz == 0 || cfg->baudrate == 0)
		return -1;

	/* BRR = PCLK / baud (oversampling by 16); rounded. */
	brr = (cfg->clk_hz + cfg->baudrate / 2u) / cfg->baudrate;
	if (brr == 0)
		brr = 1;

	/* Disable while programming. */
	wr(dev, lay->cr1, 0);

	wr(dev, lay->cr2, 0); /* 8N1 defaults */
	wr(dev, lay->cr3, 0);
	wr(dev, lay->brr, brr);

	/* Clear latched error flags: through ICR where it exists,
	 * otherwise through the F1 SR+DR read sequence. */
	if (lay->icr != 0) {
		wr(dev, lay->icr, ISR_PE | ISR_FE | ISR_ORE);
	} else {
		(void)rd(dev, lay->status);
		(void)rd(dev, lay->rdr);
	}

	/* Enable the USART, TX and RX. */
	wr(dev, lay->cr1, lay->ue | CR1_TE | CR1_RE);

	dev->state = EAS_DEVICE_STATE_READY;

	/* Register the ISR with the kernel IRQ table if the instance
	 * has an interrupt line.  The handler receives the device
	 * pointer. */
	if (cfg->irq != 0)
		eas_irq_connect(cfg->irq, 1, uart_stm32_irq_entry, dev);

	return 0;
}

static void uart_stm32_poll_send(const struct device *dev, unsigned char c)
{
	const struct uart_stm32_layout *lay = layout_of(dev);

	while ((rd(dev, lay->status) & ISR_TXE) == 0)
		;
	wr(dev, lay->tdr, c);
}

static int uart_stm32_poll_recv(const struct device *dev, unsigned char *c)
{
	const struct uart_stm32_layout *lay = layout_of(dev);

	if ((rd(dev, lay->status) & ISR_RXNE) == 0)
		return -1;
	*c = (unsigned char)rd(dev, lay->rdr);
	return 0;
}

static int uart_stm32_irq_sendbuf(const struct device *dev, const uint8_t *tx, int size)
{
	const struct uart_stm32_layout *lay = layout_of(dev);
	int i;
	for (i = 0; i < size; i++) {
		if ((rd(dev, lay->status) & ISR_TXE) == 0)
			break;
		wr(dev, lay->tdr, tx[i]);
	}
	return i;
}

static int uart_stm32_irq_recvbuf(const struct device *dev, uint8_t *rx, int size)
{
	const struct uart_stm32_layout *lay = layout_of(dev);
	int i;
	for (i = 0; i < size; i++) {
		if ((rd(dev, lay->status) & ISR_RXNE) == 0)
			break;
		rx[i] = (uint8_t)rd(dev, lay->rdr);
	}
	return i;
}

static void uart_stm32_irq_tx_enable(const struct device *dev, bool enable)
{
	const struct uart_stm32_layout *lay = layout_of(dev);
	uint32_t cr1 = rd(dev, lay->cr1);

	cr1 = enable ? (cr1 | CR1_TXEIE) : (cr1 & ~CR1_TXEIE);
	wr(dev, lay->cr1, cr1);
}

static int uart_stm32_irq_tx_ready(const struct device *dev)
{
	return (rd(dev, layout_of(dev)->status) & ISR_TXE) ? 1 : 0;
}

static void uart_stm32_irq_rx_enable(const struct device *dev, bool enable)
{
	const struct uart_stm32_layout *lay = layout_of(dev);
	uint32_t cr1 = rd(dev, lay->cr1);

	if (enable) {
		/* Drain before arming.  A stray byte (USB-serial
		 * bridges dump line noise at power-up) can leave RXNE
		 * -- and with it the interrupt request -- already
		 * asserted when RXNEIE turns on.  Genuine ST parts
		 * latch the level into the NVIC anyway; the
		 * F407-compatible clone on the Explorer board
		 * doesn't, and the request never rises again (every
		 * following byte overruns unread) -- the receive
		 * interrupt dies for the whole boot.  Reading the
		 * status + data registers clears RXNE first, so the
		 * armed request starts low and the next byte's edge
		 * is guaranteed to reach the NVIC. */
		if (lay->icr != 0)
			wr(dev, lay->icr, ISR_PE | ISR_FE | ISR_ORE);
		(void)rd(dev, lay->status);
		(void)rd(dev, lay->rdr);
		cr1 |= CR1_RXNEIE;
	} else {
		cr1 &= ~CR1_RXNEIE;
	}
	wr(dev, lay->cr1, cr1);
}

static int uart_stm32_irq_rx_ready(const struct device *dev)
{
	return (rd(dev, layout_of(dev)->status) & ISR_RXNE) ? 1 : 0;
}

static void uart_stm32_irq_update(const struct device *dev)
{
	/* Latch the current status; flags clear through ICR in the
	 * ISR entry after the callback drained the data. */
	(void)rd(dev, layout_of(dev)->status);
}

static int uart_stm32_irq_callback_set(const struct device *dev, uart_irq_callback_t cb,
				       void *user_data)
{
	struct uart_stm32_data *d = data_of(dev);
	if (d == NULL)
		return -ENOSYS;
	d->cb = cb;
	d->user_data = user_data;
	return 0;
}

/* ---------------- DMA TX (optional wiring) ------------------------- */

#define CR3_DMAT (1u << 7) /* DMA transmitter enable (CR3, both gens) */

static int uart_stm32_tx_dma_start(const struct device *dev, const void *buf, size_t len)
{
	const struct uart_stm32_config *cfg = cfg_of(dev);
	const struct device *dma = cfg->dma;
	const struct uart_stm32_layout *lay = layout_of(dev);
	struct dma_config dc = {
		.direction = DMA_MEM_TO_DEV,
		.channel = cfg->tx_channel,
		.priority = 1,
		.mem_inc = true,
		.dev_inc = false,
		.mem_width = DMA_WIDTH_BYTE,
		.dev_width = DMA_WIDTH_BYTE,
	};

	if (dma == NULL)
		return -ENOSYS;

	int rc = dma_config(dma, cfg->tx_stream, &dc);

	if (rc != 0)
		return rc;

	/* Hand the transmitter to DMA (RM0090 30.6.1: DMAT makes the
	 * UART issue TX DMA requests whenever the data register can
	 * take a byte), then arm the stream. */
	wr(dev, lay->cr3, rd(dev, lay->cr3) | CR3_DMAT);

	rc = dma_start(dma, cfg->tx_stream, (uintptr_t)buf, cfg->base + lay->tdr, (uint32_t)len);
	if (rc != 0) {
		wr(dev, lay->cr3, rd(dev, lay->cr3) & ~CR3_DMAT);
		return rc;
	}
	return 0;
}

static int uart_stm32_tx_dma_stop(const struct device *dev)
{
	const struct uart_stm32_config *cfg = cfg_of(dev);
	const struct device *dma = cfg->dma;
	const struct uart_stm32_layout *lay = layout_of(dev);

	if (dma == NULL)
		return -ENOSYS;

	dma_stop(dma, cfg->tx_stream);
	wr(dev, lay->cr3, rd(dev, lay->cr3) & ~CR3_DMAT);
	return 0;
}

/* ---------------- DMA RX (circular capture, polled drain) ---------- */

#define CR3_DMAR (1u << 6) /* DMA receiver enable (CR3, both gens)  */

/** Arm the circular RX stream.  Lazy: called on the first poll so
 *  the DMA controller's board bring-up (clock gate, IRQ wiring)
 *  has run by then -- the console initializes before it. */
static int uart_stm32_rx_dma_arm(const struct device *dev)
{
	const struct uart_stm32_config *cfg = cfg_of(dev);
	const struct uart_stm32_layout *lay = layout_of(dev);
	struct uart_stm32_data *d = data_of(dev);
	struct dma_config dc = {
		.direction = DMA_DEV_TO_MEM,
		.channel = cfg->rx_channel,
		.priority = 1,
		.mem_inc = true,
		.dev_inc = false,
		.mem_width = DMA_WIDTH_BYTE,
		.dev_width = DMA_WIDTH_BYTE,
		.circular = true,
	};
	int rc = dma_config(cfg->dma, cfg->rx_stream, &dc);

	if (rc != 0)
		return rc;

	/* Hand the receiver to DMA (DMAR makes the UART issue RX DMA
	 * requests whenever a byte lands in the data register) and
	 * let the circular stream wrap over the capture buffer
	 * forever -- hardware paces every byte, so nothing is lost
	 * regardless of when software drains. */
	wr(dev, lay->cr3, rd(dev, lay->cr3) | CR3_DMAR);

	rc = dma_start(cfg->dma, cfg->rx_stream, cfg->base + lay->rdr, (uintptr_t)d->rx_dma_buf,
		       UART_STM32_RX_DMA_BUFSIZE);
	if (rc != 0) {
		wr(dev, lay->cr3, rd(dev, lay->cr3) & ~CR3_DMAR);
		return rc;
	}

	d->rx_dma_head = 0u;
	d->rx_dma_started = true;
	return 0;
}

/** Drain whatever the circular stream has captured since the last
 *  call into @p buf.  @return the byte count, or a negative errno. */
static int uart_stm32_rx_dma_poll(const struct device *dev, uint8_t *buf, int size)
{
	const struct uart_stm32_config *cfg = cfg_of(dev);
	struct uart_stm32_data *d = data_of(dev);

	if (cfg->dma == NULL || cfg->rx_stream == 0u || buf == NULL || size <= 0)
		return -ENOSYS;

	if (!d->rx_dma_started) {
		int rc = uart_stm32_rx_dma_arm(dev);

		if (rc != 0)
			return rc;
	}

	/* The stream's remaining count walks down and reloads on each
	 * wrap; the hardware write position follows from it. */
	struct dma_status st;

	if (dma_get_status(cfg->dma, cfg->rx_stream, &st) != 0)
		return -EIO;

	uint32_t write = UART_STM32_RX_DMA_BUFSIZE - st.pending_length;
	int got = 0;

	while (d->rx_dma_head != write && got < size) {
		buf[got++] = d->rx_dma_buf[d->rx_dma_head];
		d->rx_dma_head = (d->rx_dma_head + 1u) % UART_STM32_RX_DMA_BUFSIZE;
	}
	return got;
}

/* ---------------- ops table --------------------------------------- */

const struct uart_driver_ops uart_stm32_driver_ops = {
	.poll_send = uart_stm32_poll_send,
	.poll_recv = uart_stm32_poll_recv,
	.irq_sendbuf = uart_stm32_irq_sendbuf,
	.irq_recvbuf = uart_stm32_irq_recvbuf,
	.irq_tx_enable = uart_stm32_irq_tx_enable,
	.irq_tx_ready = uart_stm32_irq_tx_ready,
	.irq_rx_enable = uart_stm32_irq_rx_enable,
	.irq_rx_ready = uart_stm32_irq_rx_ready,
	.irq_update = uart_stm32_irq_update,
	.irq_callback_set = uart_stm32_irq_callback_set,
	.tx_dma_start = uart_stm32_tx_dma_start,
	.tx_dma_stop = uart_stm32_tx_dma_stop,
	.rx_dma_poll = uart_stm32_rx_dma_poll,
};

/* ---------------- IRQ entry --------------------------------------- */

static void uart_stm32_irq_entry(int irq, void *arg)
{
	const struct device *dev = arg;

	(void)irq;
	if (dev == NULL)
		return;

	struct uart_stm32_data *d = data_of(dev);
	if (d && d->cb)
		d->cb(dev, d->user_data);

	/* Clear error flags after the callback has drained the data.
	 * RXNE clears by reading RDR and TXE by writing TDR, both done
	 * inside the callback; only the sticky error flags need ICR.
	 * The F1 generation has no ICR -- its SR+DR read sequence is
	 * completed by the status read below (the callback already
	 * read DR). */
	{
		const struct uart_stm32_layout *lay = layout_of(dev);

		if (lay->icr != 0)
			wr(dev, lay->icr, ISR_PE | ISR_FE | ISR_ORE);
		else
			(void)rd(dev, lay->status);
	}
}
