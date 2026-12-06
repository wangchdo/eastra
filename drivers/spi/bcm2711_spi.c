/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Broadcom BCM2711 SPI0 driver
 *
 * A small, self-contained polled driver for the BCM2711 SPI0
 * controller (the standard SPI/ADX/CE interface) that plugs into the
 * generic @ref spi_driver_ops abstraction defined in
 * @c <eas/drivers/spi.h>.
 *
 * Register walkthrough (BCM2711 ARM Peripherals manual, chapter 2;
 * byte offsets from the controller base):
 *
 *   CS   0x00  Control & status.  Chip-select lines CS(1:0),
 *              CPHA(2), CPOL(3), CLEAR_RX(4), CLEAR_TX(5), TA(7)
 *              transfer-active, DMAEN(8), INTD(9), INTR(10), REN(12)
 *              read-enable, LEN(13) LoSSI mode, and the read-only
 *              status group DONE(16), RXD(17) RX has byte, TXD(18)
 *              TX has space, RXR(19) needs read, RXF(20) RX full.
 *   FIFO 0x04  Data port (byte-wide).
 *   CLK  0x08  SCLK divider: f = core_clk / CDIV, CDIV even, >= 2.
 *   DLEN 0x0C  Transfer length for DMA/LoSSI modes (polled FIFO
 *              mode ignores it -- software owns the length).
 *   LTOH 0x10  LoSSI... not used here.
 *   DC   0x14  DMA thresholds, not used in polled mode.
 *
 * Polled FIFO-mode transfer: set mode bits in CS, then TA=1; push a
 * byte when TXD=1, pull a byte when RXD=1, byte for byte (full
 * duplex -- the wire is a shift-register swap, so "sending" and
 * "receiving" happen simultaneously); wait DONE and clear TA at the
 * end.
 *
 * QEMU model notes (hw/ssi/bcm2835_spi.c): the register set is
 * faithful (64-byte FIFOs instead of 16, DONE asserted as soon as
 * the TX side drains), the model has an IRQ line but the raspi4b
 * machine never routes it to the GIC -- polling only.  Two model
 * limitations matter for expectations:
 *
 *   - CS is never asserted on the bus, so real slaves that sample
 *     CS (e.g. an attached m25p80 flash) stay silent and every RX
 *     byte reads 0x00.
 *   - There is no loopback (LB) bit, so TX->RX echo cannot be
 *     tested without a slave either.
 *
 * The driver therefore exercises the full register protocol, but on
 * this machine received data is always zeros by construction.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/spi.h>
#include <sys_io.h>

#include "bcm2711_spi_prv.h"

/* ---------------- register map (byte offsets) ---------------- */

#define REG_CS   0x00 /* control & status                           */
#define REG_FIFO 0x04 /* data FIFO                                  */
#define REG_CLK  0x08 /* clock divider                              */
#define REG_DLEN 0x0C /* transfer length (DMA/LoSSI)                */
#define REG_LTOH 0x10 /* LoSSI...                                   */
#define REG_DC   0x14 /* DMA thresholds                             */

/* CS bits */
#define CS_CPHA     (1u << 2)
#define CS_CPOL     (1u << 3)
#define CS_CLEAR_RX (1u << 4)
#define CS_CLEAR_TX (1u << 5)
#define CS_TA       (1u << 7) /* transfer active                           */
/* Read-only status group (masked off on write by the model too). */
#define CS_DONE (1u << 16)
#define CS_RXD  (1u << 17)
#define CS_TXD  (1u << 18)

#define SPIN_LIMIT 1000000u

/* ---------------- accessors --------------------------------------- */

static inline const struct bcm2711_spi_config *cfg_of(const struct device *dev)
{
	return (const struct bcm2711_spi_config *)dev->config;
}

static inline struct bcm2711_spi_data *data_of(const struct device *dev)
{
	return (struct bcm2711_spi_data *)dev->data;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

static int wait_for(const struct device *dev, uint32_t mask)
{
	for (unsigned spin = 0; spin < SPIN_LIMIT; spin++) {
		if (rd(dev, REG_CS) & mask)
			return 0;
	}
	return -ETIMEDOUT;
}

/* ---------------- init -------------------------------------------- */

int bcm2711_spi_device_init(struct device *dev)
{
	if (dev == NULL || cfg_of(dev) == NULL || cfg_of(dev)->base == 0)
		return -1;

	/* Park the controller: TA=0 (also clears DONE/RXR) and flush
	 * both FIFOs. */
	wr(dev, REG_CS, CS_CLEAR_RX | CS_CLEAR_TX);

	struct bcm2711_spi_data *d = data_of(dev);
	if (d != NULL)
		d->cs_shadow = 0;

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

/* ---------------- ops --------------------------------------------- */

static int bcm2711_spi_configure(const struct device *dev, const struct spi_config *cfg)
{
	struct bcm2711_spi_data *d = data_of(dev);

	if (cfg == NULL || d == NULL)
		return -EINVAL;

	/* Clock divider: SCLK = clk_hz / CDIV, CDIV must be even and
	 * at least 2.  Round the divisor up so the real rate never
	 * exceeds max_hz. */
	uint32_t cdiv = (cfg->max_hz >= cfg_of(dev)->clk_hz)
				? 2u
				: (cfg_of(dev)->clk_hz + cfg->max_hz - 1u) / cfg->max_hz;
	cdiv &= ~1u; /* even */
	if (cdiv < 2u)
		cdiv = 2u;
	wr(dev, REG_CLK, cdiv);

	/* Cache mode bits with TA cleared; applied at transceive. */
	d->cs_shadow = (cfg->mode & 1u) ? CS_CPHA : 0;
	if (cfg->mode & 2u)
		d->cs_shadow |= CS_CPOL;

	return 0;
}

static int bcm2711_spi_transceive(const struct device *dev, const uint8_t *tx, uint8_t *rx,
				  size_t len)
{
	struct bcm2711_spi_data *d = data_of(dev);
	int rc;

	if (d == NULL)
		return -EINVAL;

	/* Flush stale FIFO content, then start the transfer. */
	wr(dev, REG_CS, d->cs_shadow | CS_CLEAR_RX | CS_CLEAR_TX);
	wr(dev, REG_CS, d->cs_shadow | CS_TA);

	for (size_t i = 0; i < len; i++) {
		rc = wait_for(dev, CS_TXD);
		if (rc != 0)
			goto out;
		wr(dev, REG_FIFO, tx ? tx[i] : 0u);

		rc = wait_for(dev, CS_RXD);
		if (rc != 0)
			goto out;
		if (rx != NULL)
			rx[i] = (uint8_t)rd(dev, REG_FIFO);
	}

	/* Wait for the last byte to leave the shifter. */
	rc = wait_for(dev, CS_DONE);
out:
	/* Park: TA=0 also clears DONE/RXR per the spec. */
	wr(dev, REG_CS, d->cs_shadow);
	return rc;
}

/* ---------------- ops table --------------------------------------- */

const struct spi_driver_ops bcm2711_spi_driver_ops = {
	.configure = bcm2711_spi_configure,
	.transceive = bcm2711_spi_transceive,
};
