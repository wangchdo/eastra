/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 SDIO host controller driver (polling)
 *
 * The host half of the SD stack (the card protocol lives in
 * sd_card.c, spoken through the host ops in the public sdio.h -- the
 * eastra equivalent of NuttX's arch/arm/src stm32_sdio layer
 * and Zephyr's drivers/sdhc):
 *
 *   - the command path: ARG/CMD with the CPSM, completion waited
 *     on the static status flags (CMDSENT / CMDREND, with a
 *     CCRCFAIL tolerated as the R3 ending ACMD41 expects -- its
 *     trailing bits are not a CRC)
 *   - the data path: DTIMER/DLEN/DCTRL with the DPSM enabled
 *     before the command (it idles in a wait state until the
 *     response lands, so the first FIFO words always have
 *     somewhere to go), then polled word-wise through the 32-word
 *     FIFO
 *   - clock and bus width: the divider runs off the 48 MHz
 *     SDIOCLK (the PLLQ output), from 400 kHz identification to a
 *     16 MHz transfer clock, WIDBUS for the 4-bit bus
 *
 * Everything is blocking/polling; DTIMER guards the card side of
 * a data transfer.  The pin muxing (PC8..PC12 + PD2, AF12,
 * pull-ups) comes from the devicetree, and the RCC APB2 gate
 * lives in the board's clock bring-up.
 */

#include <errno.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <eas/sd/sd.h>
#include <sys_io.h>

#include "sdio_stm32_prv.h"

/* ---------------- register map (RM0090, byte offsets) ------------- */

#define REG_POWER  0x000u /* power control: PWRCTRL                  */
#define REG_CLKCR  0x004u /* clock control: CLKDIV, CLKEN, WIDBUS    */
#define REG_ARG    0x008u /* command argument                        */
#define REG_CMD    0x00Cu /* command: CMDINDEX, WAITRESP, CPSMEN     */
#define REG_RESP1  0x014u /* response 1 (short resp / long [127:96]) */
#define REG_RESP2  0x018u /* response 2 (long [95:64])               */
#define REG_RESP3  0x01Cu /* response 3 (long [63:32])               */
#define REG_RESP4  0x020u /* response 4 (long [31:0])                */
#define REG_DTIMER 0x024u /* data timeout, in card bus clocks      */
#define REG_DLEN   0x028u /* data length                             */
#define REG_DCTRL  0x02Cu /* data control: DTEN, DTDIR, DBLOCKSIZE   */
#define REG_STA    0x034u /* status                                  */
#define REG_ICR    0x038u /* interrupt clear (write 1 to clear)      */
#define REG_MASK   0x03Cu /* interrupt mask (all disabled: polling)  */
#define REG_FIFO   0x080u /* data FIFO (32 words deep)               */

/* POWER */
#define POWER_PWRCTRL_ON (3u << 0) /* card clocked and powered        */

/* CLKCR */
#define CLKCR_CLKDIV_SHIFT 0u
#define CLKCR_CLKEN        (1u << 8) /* card clock enable                */
#define CLKCR_WIDBUS_SHIFT 11u
#define CLKCR_WIDBUS_D4    (1u << CLKCR_WIDBUS_SHIFT) /* 4-bit bus       */

/* CMD */
#define CMD_CPSMEN         (1u << 10) /* command path state machine enable */
#define CMD_WAITRESP_NONE  (0u << 6)
#define CMD_WAITRESP_SHORT (1u << 6) /* 48-bit response (R1/R3/R6/R7)  */
#define CMD_WAITRESP_LONG  (3u << 6) /* 136-bit response (R2: CID/CSD) */

/* DCTRL */
#define DCTRL_DTEN          (1u << 0) /* data transfer enable             */
#define DCTRL_DTDIR_CARD    (1u << 1) /* 1: card -> host (read)          */
#define DCTRL_BLOCKSIZE_512 (9u << 4) /* block length = 2^9 bytes    */

/* STA */
#define STA_CCRCFAIL (1u << 0)  /* command response CRC fail        */
#define STA_DCRCFAIL (1u << 1)  /* data block CRC fail              */
#define STA_CTIMEOUT (1u << 2)  /* command response timeout         */
#define STA_DTIMEOUT (1u << 3)  /* data timeout                     */
#define STA_TXUNDERR (1u << 4)  /* transmit FIFO underrun           */
#define STA_RXOVERR  (1u << 5)  /* receive FIFO overrun             */
#define STA_CMDREND  (1u << 6)  /* command response received (CRC ok) */
#define STA_CMDSENT  (1u << 7)  /* command sent (no response)       */
#define STA_DATAEND  (1u << 8)  /* data transfer complete           */
#define STA_STBITERR (1u << 9)  /* start bit not detected           */
#define STA_CMDACT   (1u << 11) /* command path transfer in progress */
#define STA_TXFIFOF  (1u << 16) /* transmit FIFO full               */
#define STA_RXDAVL   (1u << 21) /* receive data available           */

/* The write-1-to-clear static flags (commands + data). */
#define STATIC_FLAGS 0x5FFu

/* Data error set checked alongside every data-phase wait. */
#define DATA_ERR (STA_DCRCFAIL | STA_DTIMEOUT | STA_TXUNDERR | STA_RXOVERR | STA_STBITERR)

/* Status bits that signal a failed R1-style command response. */
#define R1_ERROR_MASK 0xFDF9E000u

/* Host-side spin bounds.  At 400 kHz a command takes <= ~200 us;
 * at 16 MHz a 512-byte block transfer takes ~300 us.  The card's
 * busy period after a write is protocol business (CMD13 polling
 * in sd_card.c), not a FIFO wait. */
#define CMD_SPIN  500000u
#define DATA_SPIN 4000000u

/* ---------------- accessors --------------------------------------- */

static inline uintptr_t base_of(const struct device *dev)
{
	const struct sdio_stm32_config *cfg = (const struct sdio_stm32_config *)dev->config;

	return cfg->base;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(base_of(dev) + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t value)
{
	sys_write32(base_of(dev) + reg, value);
}

static inline void flags_clear(const struct device *dev, uint32_t flags)
{
	wr(dev, REG_ICR, flags);
}

/** Program the divider so the card clock runs at @p hz: the
 *  divider is SDIOCLK / hz - 2, 8 bits wide. */
static int clock_set(const struct device *dev, unsigned hz)
{
	const struct sdio_stm32_config *cfg = (const struct sdio_stm32_config *)dev->config;
	uint32_t div = cfg->clock_hz / hz;

	if (cfg->clock_hz < 2u * hz || div - 2u > 0xFFu)
		return -EINVAL;

	wr(dev, REG_CLKCR,
	   (rd(dev, REG_CLKCR) & ~(0xFFu << CLKCR_CLKDIV_SHIFT)) |
		   ((div - 2u) << CLKCR_CLKDIV_SHIFT) | CLKCR_CLKEN);
	return 0;
}

/** Configure the data path for @p bytes and enable the DPSM.  It
 *  idles in a wait state until the command's response arrives, so
 *  this happens before the command for both directions. */
static void data_config(const struct device *dev, uint32_t bytes, bool from_card)
{
	/* The data timer counts card clocks and covers the WHOLE
	 * transfer including the card's busy periods: a multi-block
	 * write programs every block it absorbed, which can hold the
	 * busy line for seconds -- the 24-bit window (~0.7 s at
	 * 24 MHz) expires mid-format on big writes, so give it the
	 * full 32 bits. */
	wr(dev, REG_DTIMER, 0xFFFFFFFFu);
	wr(dev, REG_DLEN, bytes);
	wr(dev, REG_DCTRL, DCTRL_BLOCKSIZE_512 | (from_card ? DCTRL_DTDIR_CARD : 0u) | DCTRL_DTEN);
}

/* ---------------- host ops ---------------------------------------- */

static int stm32_host_request(const struct device *dev, struct sd_host_req *req)
{
	uint32_t wait;
	int rc = 0;
	unsigned spin;

	flags_clear(dev, STATIC_FLAGS);
	wr(dev, REG_ARG, req->arg);

	switch (req->resp) {
		case SD_RESP_NONE:
			wait = CMD_WAITRESP_NONE;
			break;
		case SD_RESP_LONG:
			wait = CMD_WAITRESP_LONG;
			break;
		default:
			wait = CMD_WAITRESP_SHORT;
			break;
	}
	wr(dev, REG_CMD, (req->opcode & 0x3Fu) | wait | CMD_CPSMEN);

	/* One completion flag per path: CMDSENT (no response),
	 * CMDREND (response, CRC ok) or CCRCFAIL -- which for R3 is
	 * the normal ending (its trailing bits are not a CRC).
	 * Completion requires CMDACT clear as well: right after R3
	 * the flags set while the CPSM is still finishing, and a
	 * command written then is silently dropped (HAL waits the
	 * same way). */
	for (spin = 0u; spin < CMD_SPIN; spin++) {
		uint32_t sta = rd(dev, REG_STA);

		if ((sta & (STA_CMDREND | STA_CMDSENT | STA_CCRCFAIL | STA_CTIMEOUT)) != 0u &&
		    (sta & STA_CMDACT) == 0u)
			break;
	}
	if (spin >= CMD_SPIN) {
		flags_clear(dev, STATIC_FLAGS);
		return -ETIMEDOUT;
	}

	uint32_t sta = rd(dev, REG_STA);

	if (req->resp == SD_RESP_R3) {
		/* R3: accept both endings, never check CRC. */
		if ((sta & (STA_CMDREND | STA_CCRCFAIL)) == 0u)
			rc = -EIO;
	} else if ((sta & STA_CTIMEOUT) != 0u) {
		rc = -ETIMEDOUT;
	} else if ((sta & STA_CCRCFAIL) != 0u) {
		rc = -EIO;
	}

	if (rc == 0 && req->resp != SD_RESP_NONE) {
		req->response[0] = rd(dev, REG_RESP1);
		req->response[1] = rd(dev, REG_RESP2);
		req->response[2] = rd(dev, REG_RESP3);
		req->response[3] = rd(dev, REG_RESP4);
		if (req->resp == SD_RESP_SHORT && !req->raw &&
		    (req->response[0] & R1_ERROR_MASK) != 0u)
			rc = -EIO;
	}

	/* The data phase, when the request carries one. */
	if (rc == 0 && req->buf != NULL) {
		uint32_t bytes = req->bytes;
		uint32_t words = bytes / 4u;

		data_config(dev, bytes, req->read);

		if (req->read) {
			for (uint32_t w = 0u; w < words; w++) {
				for (spin = 0u; spin < DATA_SPIN; spin++) {
					sta = rd(dev, REG_STA);

					if ((sta & DATA_ERR) != 0u) {
						rc = -EIO;
						break;
					}
					if ((sta & STA_RXDAVL) != 0u)
						break;
				}
				if (rc != 0 || spin >= DATA_SPIN) {
					rc = rc != 0 ? rc : -ETIMEDOUT;
					break;
				}

				uint32_t word = rd(dev, REG_FIFO);
				uint8_t *b = req->buf + 4u * w;

				b[0] = (uint8_t)word;
				b[1] = (uint8_t)(word >> 8);
				b[2] = (uint8_t)(word >> 16);
				b[3] = (uint8_t)(word >> 24);
			}
		} else {
			for (uint32_t w = 0u; w < words; w++) {
				const uint8_t *b = req->buf + 4u * w;
				uint32_t word = (uint32_t)b[0] | ((uint32_t)b[1] << 8) |
						((uint32_t)b[2] << 16) | ((uint32_t)b[3] << 24);

				for (spin = 0u; spin < DATA_SPIN; spin++) {
					sta = rd(dev, REG_STA);

					if ((sta & DATA_ERR) != 0u) {
						rc = -EIO;
						break;
					}
					if ((sta & STA_TXFIFOF) == 0u)
						break;
				}
				if (rc != 0 || spin >= DATA_SPIN) {
					rc = rc != 0 ? rc : -ETIMEDOUT;
					break;
				}
				wr(dev, REG_FIFO, word);
			}
		}

		/* DATAEND = the transfer finished (on writes, the
		 * card has accepted every block). */
		for (spin = 0u; rc == 0 && spin < DATA_SPIN; spin++) {
			sta = rd(dev, REG_STA);

			if ((sta & DATA_ERR) != 0u) {
				rc = -EIO;
				break;
			}
			if ((sta & STA_DATAEND) != 0u)
				break;
		}
		if (rc == 0 && spin >= DATA_SPIN)
			rc = -ETIMEDOUT;
	}

	flags_clear(dev, STATIC_FLAGS);
	return rc;
}

static int stm32_host_set_clock(const struct device *dev, unsigned hz)
{
	const struct sdio_stm32_config *cfg = (const struct sdio_stm32_config *)dev->config;
	int rc;

	/* (Re-)claim the bus pins: hosts may share one card slot,
	 * and whichever host starts a session owns the pins -- the
	 * SPI-mode host on this board drives them as plain GPIO,
	 * so every session start re-asserts the alternate
	 * function.  AF12 with pull-ups, the BSP convention. */
	rc = pinctrl_apply(cfg->pins);
	if (rc != 0)
		return rc;

	rc = clock_set(dev, hz);

	if (rc == 0)
		wr(dev, REG_POWER, POWER_PWRCTRL_ON);
	return rc;
}

static int stm32_host_set_bus_width(const struct device *dev, unsigned bits)
{
	if (bits != 1u && bits != 4u)
		return -EINVAL;

	uint32_t widbus = (bits == 4u) ? CLKCR_WIDBUS_D4 : 0u;

	wr(dev, REG_CLKCR, (rd(dev, REG_CLKCR) & ~(3u << CLKCR_WIDBUS_SHIFT)) | widbus);
	return 0;
}

const struct sd_host_ops sdio_stm32_host_ops = {
	.request = stm32_host_request,
	.set_clock = stm32_host_set_clock,
	.set_bus_width = stm32_host_set_bus_width,
};

/* ---------------- init --------------------------------------------- */

int sdio_stm32_device_init(struct device *dev)
{
	const struct sdio_stm32_config *cfg = (const struct sdio_stm32_config *)dev->config;

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->clock_hz == 0)
		return -EINVAL;

	/* Own RCC gate, straight from the DT reg base. */
	{
		int rc = stm32f4_rcc_enable((uint32_t)cfg->base);

		if (rc != 0)
			return rc;
	}

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	/* Interrupts masked, bus divided for the identification
	 * rate, card interface unpowered -- the bring-up sequence's
	 * set_clock() powers it when a card is asked for. */
	wr(dev, REG_MASK, 0);
	wr(dev, REG_POWER, 0);
	if (clock_set(dev, 400000u) != 0)
		return -EINVAL;

	/* Pin muxing lives in set_clock(): the pins are claimed per
	 * session, so a sibling host sharing the slot can use them
	 * in between. */

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
