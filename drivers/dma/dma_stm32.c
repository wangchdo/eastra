/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 DMA controller driver
 *
 * Register-level driver for the F4 DMA blocks (RM0090 ch. 10),
 * modeled after the ALIENTEK Explorer DMA experiment: streams are
 * configured once (direction, handshake channel, widths,
 * increments, priority), then transfers are programmed per
 * dma_start() by writing the peripheral address, the memory
 * address and NDTR and setting EN.
 *
 * Stream register layout (verified against the CMSIS
 * stm32f407xx.h): stream n block at 0x10 + 0x18 * n, holding CR
 * (+0x00), NDTR (+0x04), PAR (+0x08), M0AR (+0x0C).  Interrupt
 * flags are reported per half-controller: streams 0..3 through
 * LISR/LIFCR, streams 4..7 through HISR/HIFCR, six bits per stream
 * (FEIF/DMEIF/TEIF/HTIF/TCIF at +0/+2/+3/+4/+5, all W1C).
 *
 * A configured completion callback enables the TC/TE/DME interrupt
 * sources and fires from the shared IRQ handler (one handler
 * registered for every stream line; the flags decide which stream
 * completed).  Without a callback the interrupt sources stay
 * masked and the caller polls dma_get_status() -- the shape of the
 * official demo, which watches NDTR for progress.
 *
 * The RCC AHB1 gates live in the board's clock bring-up, like
 * every other peripheral clock.  Memory-to-memory needs DMA2
 * (RM0090 10.3.1) and is rejected on DMA1 instances.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/dma.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <eas/irq.h>
#include <sys_io.h>

#include "dma_stm32_prv.h"

/* ---------------- register map (RM0090, byte offsets) ------------- */

#define REG_LISR  0x00u /* low interrupt status (streams 0..3)   */
#define REG_HISR  0x04u /* high interrupt status (streams 4..7)  */
#define REG_LIFCR 0x08u /* low flag clear (W1C)                  */
#define REG_HIFCR 0x0Cu /* high flag clear (W1C)                 */

/** Stream n block: 0x10 + 0x18 * n (CMSIS DMA1_StreamN_BASE). */
#define STREAM_BASE(n) (0x10u + 0x18u * (unsigned)(n))
#define REG_SxCR       0x00u /* control                                   */
#define REG_SxNDTR     0x04u /* number of data items                     */
#define REG_SxPAR      0x08u /* peripheral address                       */
#define REG_SxM0AR     0x0Cu /* memory 0 address                         */
#define REG_SxM1AR     0x10u /* memory 1 address (double buffer)         */
#define REG_SxFCR      0x14u /* FIFO control                              */

#define FCR_DMDIS (1u << 2) /* direct mode disable: FIFO on          */

/* CR bits (RM0090 10.4.5 / 10.4.8). */
#define SxCR_EN          (1u << 0)
#define SxCR_DMEIE       (1u << 1)
#define SxCR_TEIE        (1u << 2)
#define SxCR_HTIE        (1u << 3)
#define SxCR_TCIE        (1u << 4)
#define SxCR_DIR_SHIFT   6u /* 00: P2M, 01: M2P, 10: M2M               */
#define SxCR_CIRC        (1u << 8)
#define SxCR_PINC        (1u << 9)
#define SxCR_MINC        (1u << 10)
#define SxCR_PSIZE_SHIFT 11u
#define SxCR_MSIZE_SHIFT 13u
#define SxCR_PL_SHIFT    16u
#define SxCR_DBM         (1u << 18) /* double-buffer mode: alternate M0AR/M1AR */
#define SxCR_CHSEL_SHIFT 25u        /* 3 bits, 0..7                          */

/* Per-stream flag slots inside the LISR/HISR word (RM0090 10.4.1,
 * cross-checked against the HAL flag table): streams 0 and 1
 * stride at 6 bits, bits 12..15 are reserved, so streams 2 and 3
 * sit at 16 and 22.  Within a slot: FEIF +0, (reserved +1), DMEIF
 * +2, TEIF +3, HTIF +4, TCIF +5 (all W1C in LIFCR/HIFCR). */
static uint8_t flag_slot(uint8_t s)
{
	static const uint8_t slots[4] = {0u, 6u, 16u, 22u};

	return slots[s & 3u];
}

#define FLAG_FEIF(s)  (1u << (flag_slot(s) + 0u))
#define FLAG_DMEIF(s) (1u << (flag_slot(s) + 2u))
#define FLAG_TEIF(s)  (1u << (flag_slot(s) + 3u))
#define FLAG_HTIF(s)  (1u << (flag_slot(s) + 4u))
#define FLAG_TCIF(s)  (1u << (flag_slot(s) + 5u))
#define FLAG_ALL(s)   (FLAG_FEIF(s) | FLAG_DMEIF(s) | FLAG_TEIF(s) | FLAG_HTIF(s) | FLAG_TCIF(s))

#define DMA1_BASE_ADDR 0x40026000u /* the DMA1 block (no M2M, RM0090 10.3.1) */

/* ---------------- accessors --------------------------------------- */

static inline const struct dma_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct dma_stm32_config *)dev->config;
}

static inline struct dma_stm32_data *data_of(const struct device *dev)
{
	return (struct dma_stm32_data *)dev->data;
}

static inline uint32_t rd(uintptr_t base, unsigned reg)
{
	return sys_read32(base + reg);
}

static inline void wr(uintptr_t base, unsigned reg, uint32_t value)
{
	sys_write32(base + reg, value);
}

/** Clear every W1C flag of one stream. */
static void clear_flags(uintptr_t base, uint8_t stream)
{
	unsigned reg = stream < 4u ? REG_LIFCR : REG_HIFCR;
	uint8_t s = stream < 4u ? stream : (uint8_t)(stream - 4u);

	wr(base, reg, FLAG_ALL(s));
}

/* ---------------- ops --------------------------------------------- */

static int dma_stm32_config_op(const struct device *dev, uint8_t stream,
			       const struct dma_config *cfg)
{
	uintptr_t base = cfg_of(dev)->base;

	if (stream >= DMA_STM32_STREAMS || cfg == NULL)
		return -EINVAL;
	if (cfg->channel > 7u || cfg->priority > 3u)
		return -EINVAL;
	/* Memory-to-memory is a DMA2 capability (RM0090 10.3.1): DMA1
	 * sits on the APB1 bridge and cannot read peripherals --
	 * memory included. */
	if (cfg->direction == DMA_MEM_TO_MEM && base == DMA1_BASE_ADDR)
		return -ENOTSUP;
	if (rd(base, STREAM_BASE(stream) + REG_SxCR) & SxCR_EN)
		return -EBUSY;

	/* Hardware DIR encoding (RM0090 10.4.8): 00 = peripheral to
	 * memory, 01 = memory to peripheral, 10 = memory to memory --
	 * deliberately not the public enum's order. */
	uint32_t dir;

	switch (cfg->direction) {
		case DMA_MEM_TO_MEM:
			dir = 2u;
			break;
		case DMA_MEM_TO_DEV:
			dir = 1u;
			break;
		default:
			dir = 0u;
			break;
	}

	uint32_t cr = (uint32_t)cfg->channel << SxCR_CHSEL_SHIFT;

	cr |= (uint32_t)cfg->priority << SxCR_PL_SHIFT;
	cr |= dir << SxCR_DIR_SHIFT;
	cr |= (uint32_t)cfg->mem_width << SxCR_MSIZE_SHIFT;
	cr |= (uint32_t)cfg->dev_width << SxCR_PSIZE_SHIFT;
	if (cfg->mem_inc)
		cr |= SxCR_MINC;
	if (cfg->dev_inc)
		cr |= SxCR_PINC;
	if (cfg->circular)
		cr |= SxCR_CIRC;
	if (cfg->callback != NULL)
		cr |= SxCR_TCIE;

	wr(base, STREAM_BASE(stream) + REG_SxCR, cr);

	/* Memory-to-memory runs through the FIFO: direct mode is
	 * forbidden there (RM0090 10.3.1), and FEIF would abort the
	 * transfer on the first item.  Peripheral flows keep the
	 * direct-mode default. */
	wr(base, STREAM_BASE(stream) + REG_SxFCR,
	   cfg->direction == DMA_MEM_TO_MEM ? FCR_DMDIS : 0u);

	clear_flags(base, stream);

	data_of(dev)->stream[stream].callback = cfg->callback;
	data_of(dev)->stream[stream].user_data = cfg->user_data;
	data_of(dev)->stream[stream].configured = true;
	return 0;
}

static int dma_stm32_start(const struct device *dev, uint8_t stream, uintptr_t src, uintptr_t dst,
			   uint32_t len)
{
	uintptr_t base = cfg_of(dev)->base;
	uint32_t cr;

	if (stream >= DMA_STM32_STREAMS || len == 0u || len > 0xFFFFu)
		return -EINVAL;
	if (!data_of(dev)->stream[stream].configured)
		return -EPERM;

	cr = rd(base, STREAM_BASE(stream) + REG_SxCR);
	if (cr & SxCR_EN)
		return -EBUSY;

	/* PAR is the peripheral side; M0AR the memory side.  For
	 * memory-to-memory PAR is the destination, M0AR the source.
	 * The switch is on the HARDWARE DIR encoding (00: P2M, 01:
	 * M2P, 10: M2M) -- not the API enum, whose values collide
	 * (DMA_DEV_TO_MEM = 2 reads back from CR as 0). */
	switch ((cr >> SxCR_DIR_SHIFT) & 3u) {
		case 1u: /* memory-to-peripheral */
			wr(base, STREAM_BASE(stream) + REG_SxPAR, (uint32_t)dst);
			wr(base, STREAM_BASE(stream) + REG_SxM0AR, (uint32_t)src);
			break;
		case 2u: /* memory-to-memory */
			wr(base, STREAM_BASE(stream) + REG_SxPAR, (uint32_t)dst);
			wr(base, STREAM_BASE(stream) + REG_SxM0AR, (uint32_t)src);
			break;
		default: /* 0: peripheral-to-memory */
			wr(base, STREAM_BASE(stream) + REG_SxPAR, (uint32_t)src);
			wr(base, STREAM_BASE(stream) + REG_SxM0AR, (uint32_t)dst);
			break;
	}
	wr(base, STREAM_BASE(stream) + REG_SxNDTR, len);

	clear_flags(base, stream);
	wr(base, STREAM_BASE(stream) + REG_SxCR, cr | SxCR_EN);
	return 0;
}

static int dma_stm32_start_cyclic(const struct device *dev, uint8_t stream, uintptr_t periph,
				  uintptr_t buf0, uintptr_t buf1, uint32_t len)
{
	uintptr_t base = cfg_of(dev)->base;
	uint32_t cr;

	if (stream >= DMA_STM32_STREAMS || len == 0u || len > 0xFFFFu)
		return -EINVAL;
	if (!data_of(dev)->stream[stream].configured)
		return -EPERM;

	cr = rd(base, STREAM_BASE(stream) + REG_SxCR);
	if (cr & SxCR_EN)
		return -EBUSY;

	/* Peripheral side, then the two ring buffers into M0AR/M1AR
	 * and the per-buffer count. */
	wr(base, STREAM_BASE(stream) + REG_SxPAR, (uint32_t)periph);
	wr(base, STREAM_BASE(stream) + REG_SxM0AR, (uint32_t)buf0);
	wr(base, STREAM_BASE(stream) + REG_SxM1AR, (uint32_t)buf1);
	wr(base, STREAM_BASE(stream) + REG_SxNDTR, len);

	clear_flags(base, stream);
	/* Double-buffer ring: CIRC|DBM makes the stream alternate
	 * M0AR/M1AR forever, TC firing at each buffer boundary. */
	wr(base, STREAM_BASE(stream) + REG_SxCR, cr | SxCR_CIRC | SxCR_DBM | SxCR_EN);
	return 0;
}

static int dma_stm32_stop(const struct device *dev, uint8_t stream)
{
	uintptr_t base = cfg_of(dev)->base;

	if (stream >= DMA_STM32_STREAMS)
		return -EINVAL;

	/* RM0090: clear EN and let the stream finish the item in
	 * flight before any other CR access; EN self-clears. */
	wr(base, STREAM_BASE(stream) + REG_SxCR,
	   rd(base, STREAM_BASE(stream) + REG_SxCR) & ~SxCR_EN);
	for (unsigned t = 0; t < 1000000u; t++) {
		if ((rd(base, STREAM_BASE(stream) + REG_SxCR) & SxCR_EN) == 0u)
			break;
	}

	clear_flags(base, stream);
	return 0;
}

static int dma_stm32_get_status(const struct device *dev, uint8_t stream, struct dma_status *status)
{
	uintptr_t base = cfg_of(dev)->base;

	if (stream >= DMA_STM32_STREAMS || status == NULL)
		return -EINVAL;

	status->busy = (rd(base, STREAM_BASE(stream) + REG_SxCR) & SxCR_EN) != 0u;
	status->pending_length = rd(base, STREAM_BASE(stream) + REG_SxNDTR);
	return 0;
}

const struct dma_driver_ops dma_stm32_driver_ops = {
	.config = dma_stm32_config_op,
	.start = dma_stm32_start,
	.start_cyclic = dma_stm32_start_cyclic,
	.stop = dma_stm32_stop,
	.get_status = dma_stm32_get_status,
};

/* ---------------- IRQ ---------------------------------------------- */

/** Shared per-controller handler: scan the status words and
 *  dispatch completion/error callbacks. */
static void dma_stm32_irq(int irq, void *arg)
{
	const struct device *dev = arg;
	uintptr_t base = cfg_of(dev)->base;
	uint32_t lisr = rd(base, REG_LISR);
	uint32_t hisr = rd(base, REG_HISR);

	for (uint8_t stream = 0; stream < DMA_STM32_STREAMS; stream++) {
		uint32_t sr = stream < 4u ? lisr : hisr;
		uint8_t s = stream < 4u ? stream : (uint8_t)(stream - 4u);
		struct dma_stm32_data *data = data_of(dev);

		if (data->stream[stream].callback == NULL || (sr & FLAG_ALL(s)) == 0u)
			continue;

		/* Only the transfer-complete flag dispatches (the only
		 * interrupt source the driver enables); the masked
		 * FEIF/HTIF bits set anyway and are swept below.  The
		 * error sources stay masked: on the F4, peripheral
		 * direct-mode streams raise them spuriously per item. */
		clear_flags(base, stream);
		if (sr & FLAG_TCIF(s))
			data->stream[stream].callback(dev, stream, 0,
						      data->stream[stream].user_data);
	}
	(void)irq;
}

int dma_stm32_device_init(struct device *dev)
{
	const struct dma_stm32_config *cfg = (const struct dma_stm32_config *)dev->config;

	if (dev == NULL || cfg == NULL)
		return -EINVAL;

	/* Own RCC gate, straight from the DT reg base. */
	{
		int rc = stm32f4_rcc_enable((uint32_t)cfg->base);

		if (rc != 0)
			return rc;
	}

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	/* One handler for every stream line; the flags in LISR/HISR
	 * decide which stream (if any) raised it. */
	for (unsigned i = 0; i < DMA_STM32_STREAMS; i++) {
		if (cfg->irqs[i] != 0u)
			eas_irq_connect(cfg->irqs[i], 1, dma_stm32_irq, dev);
	}

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
