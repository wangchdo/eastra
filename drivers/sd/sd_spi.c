/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief SD card host over bit-bang SPI mode
 *
 * An SD-card host controller implemented in software: the card
 * slot's four wires (SCK / CMD-as-MOSI / DAT0-as-MISO /
 * DAT3-as-CS) are plain GPIOs, and the SD "SPI mode" protocol is
 * clocked out bit by bit.  This exists for boards whose native
 * SDIO controller is unreliable -- SPI mode answers only short
 * R1-style responses (the R2 long responses the controller
 * struggles with simply never happen; CID/CSD arrive as 16-byte
 * data reads) -- with zero extra hardware: the card slot's own
 * pins, bit-banged.
 *
 * Frame handling per the SD spec's SPI chapter:
 *
 *   - commands: 6 bytes (0x40 | cmd, arg[3:0], CRC), MSB first.
 *     CRC is meaningful only for CMD0 (0x95 -- also the magic that
 *     switches a card from SD-native into SPI mode when CS is
 *     low) and CMD8 (0x87 for arg 0x1AA); every other command
 *     sends 0x00 -- cards power up with CRC off in SPI mode.
 *   - every command is answered with an R1 status byte (MSB 0)
 *     after a possible stuff byte (CMD12); ACMD41 and CMD8 carry
 *     a 4-byte payload (OCR / echo + voltage) after the R1.
 *   - data blocks ride 0xFE (read / single write) or 0xFC (multi
 *     write) tokens, end with a 2-byte CRC (dummy when CRC is
 *     off), and writes close with a data-response token plus a
 *     busy period the card signals by holding MISO low.
 *
 * The card protocol (subsys/sd/sd_card.c) drives all of the SD
 * semantics through the generic host contract; this file only
 * knows how to move bytes and tokens.
 */

#include <errno.h>
#include <stdint.h>

#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <eas/sd/sd.h>
#include <eas/sd/sd.h>
#include <sys_io.h>

#include "sd_spi_prv.h"

/* Token / response bytes of the SD SPI chapter. */
#define TOKEN_DATA_START   0xFEu /* single read / single write start  */
#define TOKEN_MULTI_WRITE  0xFCu /* multi-block write data            */
#define TOKEN_MULTI_STOP   0xFDu /* multi-block write terminator      */
#define RESP_DATA_ACCEPTED 0x05u /* write data-response (x0101)       */

#define R1_IDLE (1u << 0)
/* R1 bits treated as errors: illegal command, CRC error, erase
 * sequence, address error, parameter error.  IDLE (bit 0) is part
 * of normal bring-up, not an error. */
#define R1_ERROR_MASK 0x7Cu

#define R1_READ_TRIES    512u     /* bytes spent waiting for an R1     */
#define TOKEN_WAIT_TRIES 200000u  /* bytes spent waiting for 0xFE      */
#define BUSY_WAIT_TRIES  1000000u /* bytes the card may hold DO low    */

/* ---------------- accessors --------------------------------------- */

static inline const struct sd_spi_config *cfg_of(const struct device *dev)
{
	return (const struct sd_spi_config *)dev->config;
}

static inline struct sd_spi_data *data_of(const struct device *dev)
{
	return (struct sd_spi_data *)dev->data;
}

static inline void half_bit(const struct device *dev)
{
	struct sd_spi_data *data = data_of(dev);

	for (volatile unsigned j = 0u; j < data->half_delay; j++)
		;
}

/** Shift one byte out on MOSI / one in on MISO, MSB first, clock
 *  idling low (SPI mode 0).  The card launches MISO on the clock's
 *  falling edge and expects MOSI sampled on the rising edge, so
 *  MISO is sampled while the clock is high.  @p out 0xFF is the
 *  standard way to clock the card's output. */
static uint8_t spi_byte(const struct device *dev, uint8_t out)
{
	const struct sd_spi_config *cfg = cfg_of(dev);
	struct sd_spi_data *data = data_of(dev);
	uint8_t in = 0u;

	if (data->fast) {
		for (int i = 7; i >= 0; i--) {
			*(data->mosi_bsrr) = (out >> i) & 1u ? data->mosi_set : data->mosi_reset;
			*(data->clk_bsrr) = data->clk_set;
			/* five nops ~= 30 ns of clock-high before the
			 * sample: the card's MISO launches within 50 ns
			 * of the edge and the IDR read itself adds pipe
			 * latency on top. */
			__asm volatile("nop\nnop\nnop\nnop\nnop");
			if ((*(data->miso_idr) & data->miso_mask) != 0u)
				in |= (uint8_t)(1u << i);
			__asm volatile("nop\nnop");
			*(data->clk_bsrr) = data->clk_reset;
			__asm volatile("nop\nnop\nnop");
		}
		return in;
	}

	for (int i = 7; i >= 0; i--) {
		gpio_set(cfg->mosi_bank, cfg->mosi_pin, ((out >> i) & 1u) != 0u);
		gpio_set(cfg->clk_bank, cfg->clk_pin, true);
		half_bit(dev);
		if (gpio_get(cfg->miso_bank, cfg->miso_pin) > 0)
			in |= (uint8_t)(1u << i);
		gpio_set(cfg->clk_bank, cfg->clk_pin, false);
		half_bit(dev);
	}
	return in;
}

static inline void cs_assert(const struct device *dev)
{
	struct sd_spi_data *data = data_of(dev);

	if (data->fast)
		*(data->cs_bsrr) = data->cs_reset;
	else
		gpio_set(cfg_of(dev)->cs_bank, cfg_of(dev)->cs_pin, false);
}

static inline void cs_deassert(const struct device *dev)
{
	struct sd_spi_data *data = data_of(dev);

	if (data->fast)
		*(data->cs_bsrr) = data->cs_set;
	else
		gpio_set(cfg_of(dev)->cs_bank, cfg_of(dev)->cs_pin, true);
	/* One idle clock: the card releases MISO no earlier than
	 * one clock after CS rises. */
	(void)spi_byte(dev, 0xFFu);
}

/** CRC7 over the command frame content (index + 32-bit argument,
 *  MSB first, polynomial x^7 + x^3 + 1, terminated with bit 1).
 *  Only CMD0 (0x95 -- the SPI-mode entry magic) and CMD8 need a
 *  real CRC; the rest go out as 0x00 with the card's CRC off. */
static uint8_t spi_crc7(unsigned opcode, uint32_t arg)
{
	(void)arg;

	if (opcode == 0u)
		return 0x95u;
	if (opcode == 8u)
		return 0x87u; /* arg 0x000001AA */
	return 0x00u;
}

/* ---------------- host ops ---------------------------------------- */

static int sd_spi_request(const struct device *dev, struct sd_host_req *req)
{
	uint8_t r1 = 0xFFu;
	unsigned t;
	int rc = 0;

	/* Assert CS, then wait out any busy period the card is
	 * still signalling on MISO. */
	cs_assert(dev);
	for (t = 0u; t < BUSY_WAIT_TRIES; t++) {
		if (spi_byte(dev, 0xFFu) == 0xFFu)
			break;
	}

	/* >= 74 clock warm-up ahead of the very first CMD0 (which
	 * doubles as the native -> SPI mode switch, CS low, CRC
	 * 0x95). */
	if (req->opcode == 0u) {
		for (t = 0u; t < 10u; t++)
			(void)spi_byte(dev, 0xFFu);
	}

	spi_byte(dev, (uint8_t)(0x40u | req->opcode));
	spi_byte(dev, (uint8_t)(req->arg >> 24));
	spi_byte(dev, (uint8_t)(req->arg >> 16));
	spi_byte(dev, (uint8_t)(req->arg >> 8));
	spi_byte(dev, (uint8_t)req->arg);
	spi_byte(dev, spi_crc7(req->opcode, req->arg));

	if (req->opcode == 12u)
		(void)spi_byte(dev, 0xFFu); /* stuff byte before R1 */

	/* R1: MSB 0 marks the real status byte. */
	for (t = 0u; t < R1_READ_TRIES; t++) {
		r1 = spi_byte(dev, 0xFFu);

		if ((r1 & 0x80u) == 0u)
			break;
	}
	if (t >= R1_READ_TRIES) {
		cs_deassert(dev);
		return -ETIMEDOUT;
	}

	req->response[0] = r1;
	if (!req->raw && (r1 & R1_ERROR_MASK) != 0u)
		rc = -EIO;

	/* R3/R7 carry their 4-byte payload (OCR / echo + voltage)
	 * right behind the R1, big-endian. */
	if (rc == 0 && (req->resp == SD_RESP_R3 || req->resp == SD_RESP_R7)) {
		uint32_t v = 0u;

		v = (uint32_t)spi_byte(dev, 0xFFu) << 24;
		v |= (uint32_t)spi_byte(dev, 0xFFu) << 16;
		v |= (uint32_t)spi_byte(dev, 0xFFu) << 8;
		v |= (uint32_t)spi_byte(dev, 0xFFu);
		req->response[0] = v;
	}

	/* The data phase, when the request carries one. */
	if (rc == 0 && req->buf != NULL) {
		if (req->read) {
			for (uint32_t done = 0u; done < req->bytes; done += SD_BLOCK_SIZE) {
				/* Data tokens start with 0xFE. */
				for (t = 0u; t < TOKEN_WAIT_TRIES; t++) {
					uint8_t tok = spi_byte(dev, 0xFFu);

					if (tok == TOKEN_DATA_START)
						break;
					if (tok != 0xFFu) {
						rc = -EIO;
						break;
					}
				}
				if (rc != 0)
					break;

				/* A lap is one block -- or the tail of
				 * a short read (CID/CSD arrive as a
				 * single 16-byte block). */
				uint32_t len = req->bytes - done;

				if (len > SD_BLOCK_SIZE)
					len = SD_BLOCK_SIZE;
				for (uint32_t i = 0u; i < len; i++)
					req->buf[done + i] = spi_byte(dev, 0xFFu);
				/* CRC16 -- discarded (CRC off). */
				(void)spi_byte(dev, 0xFFu);
				(void)spi_byte(dev, 0xFFu);
			}
		} else {
			uint32_t blocks = req->bytes / SD_BLOCK_SIZE;
			/* CMD25 (multi) frames every block with the
			 * 0xFC token and closes with the 0xFD stop
			 * token; 0xFE belongs to CMD24 alone. */
			bool multi = blocks > 1u;

			for (uint32_t b = 0u; b < blocks && rc == 0; b++) {
				spi_byte(dev, multi ? TOKEN_MULTI_WRITE : TOKEN_DATA_START);
				for (uint32_t i = 0u; i < SD_BLOCK_SIZE; i++)
					(void)spi_byte(dev, req->buf[b * SD_BLOCK_SIZE + i]);
				(void)spi_byte(dev, 0xFFu); /* dummy CRC */
				(void)spi_byte(dev, 0xFFu);

				/* Data-response token (x0101 = OK). */
				uint8_t resp = 0u;

				for (t = 0u; t < BUSY_WAIT_TRIES; t++) {
					resp = spi_byte(dev, 0xFFu);

					if ((resp & 0x11u) == 0x01u)
						break; /* saw the 0101 pattern */
				}
				if (t >= BUSY_WAIT_TRIES || (resp & 0x1Fu) != RESP_DATA_ACCEPTED)
					rc = -EIO;

				/* Busy: the card holds MISO low while
				 * programming. */
				for (t = 0u; rc == 0u && t < BUSY_WAIT_TRIES; t++) {
					if (spi_byte(dev, 0xFFu) == 0xFFu)
						break;
				}
				if (rc == 0 && t >= BUSY_WAIT_TRIES)
					rc = -ETIMEDOUT;
			}

			if (multi && rc == 0) {
				/* Stop token, then the programming
				 * busy period it triggers. */
				spi_byte(dev, TOKEN_MULTI_STOP);
				for (t = 0u; t < BUSY_WAIT_TRIES; t++) {
					if (spi_byte(dev, 0xFFu) == 0xFFu)
						break;
				}
				if (t >= BUSY_WAIT_TRIES)
					rc = -ETIMEDOUT;
			}
		}
	}

	cs_deassert(dev);
	return rc;
}

static int sd_spi_set_clock(const struct device *dev, unsigned hz)
{
	const struct sd_spi_config *cfg = cfg_of(dev);
	struct sd_spi_data *data = data_of(dev);

	/* (Re-)claim the bus pins: hosts may share one card slot,
	 * and whichever host starts a session owns the pins -- the
	 * native SDIO host on this board re-muxes them to its
	 * alternate function, so every session start re-asserts
	 * the GPIO mode.  Bus idle state: SCK low (SPI mode 0),
	 * MOSI high, MISO an input pulled up, CS high (deselected
	 * -- with the slot's 47K DAT3 pull-up the card powers up
	 * in SD-native mode and the first CMD0 switches it into
	 * SPI). */
	gpio_set(cfg->cs_bank, cfg->cs_pin, true);
	gpio_set(cfg->mosi_bank, cfg->mosi_pin, true);
	gpio_set(cfg->clk_bank, cfg->clk_pin, false);

	int rc = gpio_config(cfg->clk_bank, cfg->clk_pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);

	if (rc == 0)
		rc = gpio_config(cfg->mosi_bank, cfg->mosi_pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	if (rc == 0)
		rc = gpio_config(cfg->cs_bank, cfg->cs_pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	if (rc == 0)
		rc = gpio_config(cfg->miso_bank, cfg->miso_pin, GPIO_DIR_INPUT, GPIO_PULL_UP);
	if (rc != 0)
		return rc;

	/* Two bit rates: identification (~500 kHz with the loop
	 * padding) and transfer (full GPIO speed, ~2-4 MHz). */
	data->half_delay = hz > 1000000u ? 0u : 8u;

	/* Arm the direct-register fast path when the banks expose
	 * their MMIO bases (STM32: BSRR +0x18, IDR +0x10).  The
	 * gpio API stays the bring-up path either way. */
	uintptr_t clk_base, mosi_base, miso_base, cs_base;

	data->fast = gpio_reg_base(cfg->clk_bank, &clk_base) == 0 &&
		     gpio_reg_base(cfg->mosi_bank, &mosi_base) == 0 &&
		     gpio_reg_base(cfg->miso_bank, &miso_base) == 0 &&
		     gpio_reg_base(cfg->cs_bank, &cs_base) == 0;
	if (data->fast) {
		data->clk_bsrr = (volatile uint32_t *)(clk_base + 0x18u);
		data->clk_set = 1u << cfg->clk_pin;
		data->clk_reset = 1u << (cfg->clk_pin + 16u);
		data->mosi_bsrr = (volatile uint32_t *)(mosi_base + 0x18u);
		data->mosi_set = 1u << cfg->mosi_pin;
		data->mosi_reset = 1u << (cfg->mosi_pin + 16u);
		data->miso_idr = (volatile uint32_t *)(miso_base + 0x10u);
		data->miso_mask = 1u << cfg->miso_pin;
		data->cs_bsrr = (volatile uint32_t *)(cs_base + 0x18u);
		data->cs_set = 1u << cfg->cs_pin;
		data->cs_reset = 1u << (cfg->cs_pin + 16u);
	}
	return 0;
}

static int sd_spi_set_bus_width(const struct device *dev, unsigned bits)
{
	(void)dev;
	(void)bits;
	return 0; /* SPI mode is 1-bit by definition */
}

const struct sd_host_ops sd_spi_host_ops = {
	.request = sd_spi_request,
	.set_clock = sd_spi_set_clock,
	.set_bus_width = sd_spi_set_bus_width,
	.spi_mode = true,
};

/* ---------------- init --------------------------------------------- */

int sd_spi_device_init(struct device *dev)
{
	struct sd_spi_data *data = (struct sd_spi_data *)dev->data;

	if (dev == NULL)
		return -EINVAL;

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	/* Pin muxing lives in set_clock(): the pins are claimed per
	 * session, so a sibling host sharing the slot can use them
	 * in between. */

	data->half_delay = 8u; /* identification rate to start */

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
