/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 GPIO bit-bang (software) I2C driver
 *
 * Master-mode I2C over two GPIO pins, plugged into the generic
 * @ref i2c_driver_ops abstraction.  The transaction sequences follow
 * ALIENTEK's proven software-I2C timing for the Explorer board,
 * whose I2C devices (24C02 EEPROM and, per the board manual, a
 * 3-axis magnetometer and an audio codec) hang off two GPIO pins
 * rather than the hardware controller.
 *
 * Pin model (mirrors the ALIENTEK demo):
 *   - SCL: push-pull output, driven by the master (single-master
 *     bus; no clock stretching is supported by design).
 *   - SDA: open-drain output -- driving 0 pulls the line low,
 *     driving 1 releases it to the pull-up, and the level can then
 *     be read back for ACK detection.
 *
 * Why software: on the F407-compatible clone populating the board
 * the hardware I2C1 block starts a transfer (SB sets) but then
 * holds SCL low forever -- the transfer never reaches the 9th
 * clock.  GPIO-timed transactions on the same pins complete
 * flawlessly, so the board instances this driver instead.
 *
 * The pins are configured at init (this driver owns them while
 * bound): both pulled up, SCL push-pull, SDA open-drain.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <eas/drivers/i2c.h>

#include "i2c_soft_stm32_prv.h"

/* ---------------- helpers ----------------------------------------- */

static inline const struct i2c_soft_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct i2c_soft_stm32_config *)dev->config;
}

static void delay_half(const struct device *dev)
{
	const struct i2c_soft_stm32_config *cfg = cfg_of(dev);

	for (volatile unsigned int i = 0; i < cfg->delay; i++)
		;
}

static void scl(const struct device *dev, bool v)
{
	gpio_set(cfg_of(dev)->bank, cfg_of(dev)->scl, v);
}

/* Clock-stretching tolerance: slaves like the GT9xxx hold SCL low
 * while they fetch register data.  The master must not clock the
 * next bit until the line physically reads high -- driving the pin
 * alone is not enough, the slave would desynchronize, drop off the
 * transfer and float SDA (reads return trailing 0xff garbage).
 * Bounded wait: a permanently-low SCL is a bus fault, not a
 * stretch; give up rather than hang the caller. */
static bool scl_wait_high(const struct device *dev)
{
	if (gpio_get(cfg_of(dev)->bank, cfg_of(dev)->scl) != 0)
		return true;
	for (volatile unsigned int i = 0; i < 5000u; i++) {
		if (gpio_get(cfg_of(dev)->bank, cfg_of(dev)->scl) != 0)
			return true;
	}
	return false;
}

/* SDA may live on a different GPIO bank than SCL (the touch bus on
 * the Explorer rides SCL PB0 / SDA PF11): fall back to bank. */
static const struct device *sda_bank_of(const struct device *dev)
{
	const struct i2c_soft_stm32_config *cfg = cfg_of(dev);

	return cfg->sda_bank != NULL ? cfg->sda_bank : cfg->bank;
}

static void sda(const struct device *dev, bool v)
{
	gpio_set(sda_bank_of(dev), cfg_of(dev)->sda, v);
}

static bool sda_read(const struct device *dev)
{
	return gpio_get(sda_bank_of(dev), cfg_of(dev)->sda) != 0;
}

/* ---------------- bus primitives (ALIENTEK sequence) --------------- */

static void i2c_start(const struct device *dev)
{
	sda(dev, true);
	scl(dev, true);
	delay_half(dev);
	sda(dev, false); /* START: SDA falls while SCL is high */
	delay_half(dev);
	scl(dev, false); /* hold the bus */
	delay_half(dev);
}

static void i2c_stop(const struct device *dev)
{
	sda(dev, false);
	delay_half(dev);
	scl(dev, true);
	delay_half(dev);
	sda(dev, true); /* STOP: SDA rises while SCL is high */
	delay_half(dev);
}

/** Shift out one byte; returns 0 ACKed, -EIO NACKed. */
static int i2c_send_byte(const struct device *dev, uint8_t b)
{
	for (unsigned int t = 0; t < 8u; t++) {
		sda(dev, (b & 0x80u) != 0);
		delay_half(dev);
		scl(dev, true);
		if (!scl_wait_high(dev))
			return -EIO;
		delay_half(dev);
		scl(dev, false);
		b <<= 1;
	}
	sda(dev, true); /* release SDA for the ACK slot */
	delay_half(dev);

	scl(dev, true);
	if (!scl_wait_high(dev))
		return -EIO;
	delay_half(dev);
	int nack = sda_read(dev) ? -EIO : 0;
	scl(dev, false);
	delay_half(dev);
	return nack;
}

/** Read one byte; ACK it when @p ack is true, NACK the last byte. */
static uint8_t i2c_read_byte(const struct device *dev, bool ack)
{
	uint8_t v = 0;

	sda(dev, true); /* release SDA: the slave drives */
	for (unsigned int t = 0; t < 8u; t++) {
		v <<= 1;
		scl(dev, true);
		if (!scl_wait_high(dev))
			return 0xFFu;
		delay_half(dev);
		if (sda_read(dev))
			v |= 1u;
		scl(dev, false);
		delay_half(dev);
	}

	/* ACK slot: an ACK pulls SDA low, a NACK releases it high --
	 * open-drain semantics invert the level the pin is driven to. */
	sda(dev, !ack);
	delay_half(dev);
	scl(dev, true);
	if (!scl_wait_high(dev))
		return v;
	delay_half(dev);
	scl(dev, false);
	delay_half(dev);
	sda(dev, true);
	return v;
}

/* ---------------- init -------------------------------------------- */

int i2c_soft_stm32_device_init(struct device *dev)
{
	if (dev == NULL || cfg_of(dev) == NULL)
		return -1;

	const struct i2c_soft_stm32_config *cfg = cfg_of(dev);

	if (cfg->bank == NULL || cfg->scl >= 16u || cfg->sda >= 16u || cfg->scl == cfg->sda)
		return -1;

	/* SCL: open-drain like SDA.  I2C clocks are open-drain by
	 * spec so slaves may stretch them (hold SCL low while they
	 * fetch data); a push-pull master would drive against the
	 * slave's pull-down, glitching the bus (bit corruption) and
	 * defeating any stretch wait.  The external pull-up (plus
	 * the pad's internal one) brings the line high. */
	gpio_config(cfg->bank, cfg->scl, GPIO_DIR_OUTPUT, GPIO_PULL_UP);
	gpio_set_open_drain(cfg->bank, cfg->scl, true);
	gpio_set(cfg->bank, cfg->scl, true);
	gpio_config(sda_bank_of(dev), cfg->sda, GPIO_DIR_OUTPUT, GPIO_PULL_UP);
	gpio_set_open_drain(sda_bank_of(dev), cfg->sda, true);
	gpio_set(sda_bank_of(dev), cfg->sda, true);

	/* Bus idle, then release any slave wedged by earlier traffic. */
	sda(dev, true);
	scl(dev, true);
	delay_half(dev);
	i2c_stop(dev);

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

/* ---------------- ops --------------------------------------------- */

static int i2c_soft_stm32_write(const struct device *dev, uint8_t addr, const uint8_t *buf,
				size_t len)
{
	if (buf == NULL && len != 0)
		return -EINVAL;

	i2c_start(dev);
	int rc = i2c_send_byte(dev, (uint8_t)(addr << 1));

	if (rc == 0) {
		for (size_t i = 0; i < len; i++) {
			rc = i2c_send_byte(dev, buf[i]);
			if (rc != 0)
				break;
		}
	}
	i2c_stop(dev);
	return rc;
}

static int i2c_soft_stm32_read(const struct device *dev, uint8_t addr, uint8_t *buf, size_t len)
{
	if (buf == NULL || len == 0)
		return -EINVAL;

	i2c_start(dev);
	int rc = i2c_send_byte(dev, (uint8_t)((addr << 1) | 1u));

	if (rc == 0) {
		for (size_t i = 0; i < len; i++)
			buf[i] = i2c_read_byte(dev, i + 1u < len);
	}
	i2c_stop(dev);
	return rc;
}

/* Combined write-then-read as ONE transaction: repeated START
 * between the address/reg phase and the data phase, no STOP --
 * devices like the GT9xxx hold register state across a STOP and
 * restart the pointer, garbling multi-byte reads. */
static int i2c_soft_stm32_write_read(const struct device *dev, uint8_t addr, const uint8_t *wbuf,
				     size_t wlen, uint8_t *rbuf, size_t rlen)
{
	if ((wbuf == NULL && wlen != 0) || (rbuf == NULL && rlen != 0))
		return -EINVAL;

	i2c_start(dev);
	int rc = i2c_send_byte(dev, (uint8_t)(addr << 1));

	for (size_t i = 0; rc == 0 && i < wlen; i++)
		rc = i2c_send_byte(dev, wbuf[i]);

	if (rc == 0 && rlen != 0) {
		i2c_start(dev); /* repeated START: switch to read */
		rc = i2c_send_byte(dev, (uint8_t)((addr << 1) | 1u));
		for (size_t i = 0; rc == 0 && i < rlen; i++)
			rbuf[i] = i2c_read_byte(dev, i + 1u < rlen);
	}
	i2c_stop(dev);
	return rc;
}

static int i2c_soft_stm32_probe(const struct device *dev, uint8_t addr)
{
	i2c_start(dev);
	int rc = i2c_send_byte(dev, (uint8_t)(addr << 1));

	i2c_stop(dev);
	return (rc != 0) ? -ENODEV : 0;
}

/* ---------------- ops table --------------------------------------- */

const struct i2c_driver_ops i2c_soft_stm32_driver_ops = {
	.write = i2c_soft_stm32_write,
	.read = i2c_soft_stm32_read,
	.write_read = i2c_soft_stm32_write_read,
	.probe = i2c_soft_stm32_probe,
};
