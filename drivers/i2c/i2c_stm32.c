/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 I2C controller driver (master mode, polled)
 *
 * A small, self-contained master-mode driver for the F1/F4-era I2C
 * block that plugs into the generic @ref i2c_driver_ops abstraction
 * defined in @c <eas/drivers/i2c.h>.
 *
 * Register walkthrough (RM0090 chapter 27; byte offsets from the
 * peripheral base -- I2C1 at 0x40005400, I2C2 at 0x40005800, both on
 * APB1):
 *
 *   CR1   0x00  PE(0) peripheral enable, START(8), STOP(9), ACK(10),
 *               SWRST(15) software reset.
 *   CR2   0x04  FREQ[5:0]: APB input clock in MHz -- drives the
 *               internal timing generators, MUST be programmed
 *               before any transfer.
 *   DR    0x10  Data register (TX and RX share it).
 *   SR1   0x14  SB(0) start sent, ADDR(1) address acknowledged,
 *               BTF(2) byte transfer finished, STOPF(4) stop
 *               detected, RXNE(6), TXE(7), BERR(8), AF(9) ack
 *               failure.  SB/ADDR/STOPF/AF/BERR clear through the
 *               documented read sequences (see below).
 *   SR2   0x18  MSL(0) master, BUSY(1) bus busy, TRA(2) transmitter.
 *               Reading SR2 is the second half of the ADDR/SB clear
 *               sequences.
 *   CCR   0x1C  F/S(15) fast mode, CCR[11:0]: SCL divider from
 *               PCLK (standard mode: PCLK / (2 * F_SCL)).
 *   TRISE 0x20  Max rise time in PCLK cycles: FREQ + 1 for
 *               standard mode (1000 ns max rise).
 *
 * Clearing semantics worth their weight in debugging hours:
 *
 *   - SB:   read SR1, then write DR (the address byte).
 *   - ADDR: read SR1, then read SR2.
 *   - AF/BERR: write 0 to the bit in SR1.
 *
 * Board bring-up contract (like every other driver): RCC APB1 gate
 * and the SCL/SDA pin muxing (AF4, open-drain, pulled up) belong to
 * the board; the driver only programs the I2C block itself.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/i2c.h>
#include <sys_io.h>

#include "i2c_stm32_prv.h"

/* ---------------- register map (byte offsets) ---------------- */

#define REG_CR1   0x00
#define REG_CR2   0x04
#define REG_OAR1  0x08
#define REG_DR    0x10
#define REG_SR1   0x14
#define REG_SR2   0x18
#define REG_CCR   0x1C
#define REG_TRISE 0x20

/* CR1 bits */
#define CR1_PE    (1u << 0)  /* peripheral enable                     */
#define CR1_START (1u << 8)  /* generate START                        */
#define CR1_STOP  (1u << 9)  /* generate STOP                         */
#define CR1_ACK   (1u << 10) /* ACK enable (rx)                       */
#define CR1_SWRST (1u << 15) /* software reset                        */

/* SR1 bits */
#define SR1_SB   (1u << 0) /* start bit sent                        */
#define SR1_ADDR (1u << 1) /* address sent / matched                */
#define SR1_BTF  (1u << 2) /* byte transfer finished                */
#define SR1_RXNE (1u << 6) /* data register not empty (rx)          */
#define SR1_TXE  (1u << 7) /* data register empty (tx)              */
#define SR1_BERR (1u << 8) /* bus error                             */
#define SR1_AF   (1u << 9) /* acknowledge failure (NACK)            */

/* SR2 bits */
#define SR2_BUSY (1u << 1) /* bus busy                              */
#define SR2_TRA  (1u << 2) /* transmitter mode                      */

/* Bound the busy-waits: a stuck bus (missing pull-ups, wedged
 * slave clock-stretching forever) must not hang the caller. */
#define SPIN_LIMIT 1000000u

/* ---------------- accessors --------------------------------------- */

static inline const struct i2c_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct i2c_stm32_config *)dev->config;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

static int wait_sr1(const struct device *dev, uint32_t mask, uint32_t want)
{
	for (unsigned spin = 0; spin < SPIN_LIMIT; spin++) {
		uint32_t sr1 = rd(dev, REG_SR1);

		if ((sr1 & SR1_AF) != 0) {
			wr(dev, REG_SR1, SR1_AF); /* W1C */
			return -EIO;              /* NACK from slave */
		}
		if ((sr1 & mask) == want)
			return 0;
	}
	return -ETIMEDOUT;
}

static void stop(const struct device *dev)
{
	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_STOP);
	/* Let the STOP hit the wire before the next transaction
	 * grabs the bus. */
	(void)rd(dev, REG_SR1);
}

/** Software reset: recovers a controller stuck mid-transfer. */
static void swreset(const struct device *dev)
{
	uint32_t cr1 = rd(dev, REG_CR1);

	wr(dev, REG_CR1, cr1 | CR1_SWRST);
	wr(dev, REG_CR1, cr1 & ~CR1_SWRST);
	wr(dev, REG_CR1, cr1); /* PE back on */
}

/* ---------------- init -------------------------------------------- */

int i2c_stm32_device_init(struct device *dev)
{
	if (dev == NULL || cfg_of(dev) == NULL || cfg_of(dev)->base == 0)
		return -1;

	const struct i2c_stm32_config *cfg = cfg_of(dev);
	unsigned int pclk_mhz = cfg->pclk / 1000000u;

	if (cfg->scl == 0 || cfg->scl > 100000u || pclk_mhz == 0 || pclk_mhz > 60u)
		return -1;

	/* Reset state, then the timing generators.  FREQ must be
	 * programmed while PE = 0 (RM0090). */
	wr(dev, REG_CR1, CR1_SWRST);
	wr(dev, REG_CR1, 0);

	/* On the F407-compatible clone populating the Explorer board,
	 * the register writes right after the software-reset release
	 * are dropped (same pattern as the SYSCFG RMII selection).
	 * Settle, then write the timing registers twice. */
	for (volatile uint32_t i = 0; i < 200u; i++)
		;

	wr(dev, REG_CR2, pclk_mhz); /* FREQ[5:0] */
	wr(dev, REG_CR2, pclk_mhz);

	/* Standard mode: CCR = PCLK / (2 * F_SCL). */
	wr(dev, REG_CCR, cfg->pclk / (2u * cfg->scl));
	wr(dev, REG_CCR, cfg->pclk / (2u * cfg->scl));

	/* Standard mode rise-time limit: (1000 ns / PCLK period) + 1. */
	wr(dev, REG_TRISE, pclk_mhz + 1u);
	wr(dev, REG_TRISE, pclk_mhz + 1u);

	wr(dev, REG_OAR1, 0); /* don't answer as a slave */

	wr(dev, REG_CR1, CR1_PE | CR1_ACK);

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

/* ---------------- ops --------------------------------------------- */

static int i2c_stm32_start(const struct device *dev, uint8_t addr, bool read)
{
	int rc;

	/* Bus must be idle; a wedged slave can hold SDA low
	 * forever -- report that instead of hanging. */
	rc = wait_sr1(dev, 0, 0); /* cheap AF pre-check only */
	if (rc == -EIO)
		return rc;

	for (unsigned spin = 0; spin < SPIN_LIMIT; spin++) {
		if ((rd(dev, REG_SR2) & SR2_BUSY) == 0)
			break;
		if (spin + 1 == SPIN_LIMIT)
			return -ETIMEDOUT;
	}

	/* START, then wait for SB and clear it (read SR1, write DR). */
	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_START);

	bool sb = false;

	for (unsigned spin = 0; spin < SPIN_LIMIT; spin++) {
		uint32_t sr1 = rd(dev, REG_SR1);

		if ((sr1 & SR1_AF) != 0) {
			wr(dev, REG_SR1, SR1_AF);
			stop(dev);
			return -EIO;
		}
		if ((sr1 & SR1_SB) != 0) {
			sb = true;
			break;
		}
	}
	if (!sb)
		return -ETIMEDOUT;

	(void)rd(dev, REG_SR1);                                    /* clear SB ... */
	wr(dev, REG_DR, (uint32_t)(addr << 1) | (read ? 1u : 0u)); /* ... with the address */

	/* Wait ADDR (ACK) and clear it (read SR1, read SR2). */
	for (unsigned spin = 0; spin < SPIN_LIMIT; spin++) {
		uint32_t sr1 = rd(dev, REG_SR1);

		if ((sr1 & SR1_AF) != 0) {
			wr(dev, REG_SR1, SR1_AF);
			stop(dev);
			return -ENODEV; /* no slave at this address */
		}
		if ((sr1 & SR1_ADDR) != 0) {
			(void)rd(dev, REG_SR1);
			(void)rd(dev, REG_SR2); /* clears ADDR */
			return 0;
		}
	}
	return -ETIMEDOUT;
}

static int i2c_stm32_write(const struct device *dev, uint8_t addr, const uint8_t *buf, size_t len)
{
	int rc;

	if (len == 0)
		return -EINVAL;

	rc = i2c_stm32_start(dev, addr, false);
	if (rc != 0)
		return rc;

	for (size_t i = 0; i < len; i++) {
		rc = wait_sr1(dev, SR1_TXE, SR1_TXE);
		if (rc != 0) {
			stop(dev);
			return rc;
		}
		wr(dev, REG_DR, buf[i]);
	}

	/* Wait for the last byte to actually leave the shift
	 * register (BTF) before STOP, or the frame is truncated. */
	rc = wait_sr1(dev, SR1_BTF, SR1_BTF);
	if (rc != 0) {
		stop(dev);
		return rc;
	}

	stop(dev);
	return 0;
}

static int i2c_stm32_read(const struct device *dev, uint8_t addr, uint8_t *buf, size_t len)
{
	int rc;

	if (len == 0)
		return -EINVAL;
	if (len == 1) {
		/* Single byte: ACK must be disabled BEFORE clearing
		 * ADDR, or the slave keeps clocking data out. */
		wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_ACK);
	}

	rc = i2c_stm32_start(dev, addr, true);
	if (rc != 0) {
		wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_ACK);
		return rc;
	}

	if (len == 1) {
		/* ADDR already cleared inside start(); wait for the
		 * byte, then STOP before reading DR (reading DR while
		 * RXNE with ACK off lets the master STOP cleanly). */
		rc = wait_sr1(dev, SR1_RXNE, SR1_RXNE);
		stop(dev);
		if (rc != 0)
			return rc;
		buf[0] = (uint8_t)rd(dev, REG_DR);
		wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_ACK);
		return 0;
	}

	for (size_t i = 0; i < len; i++) {
		rc = wait_sr1(dev, SR1_RXNE, SR1_RXNE);
		if (rc != 0) {
			stop(dev);
			wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_ACK);
			return rc;
		}
		if (i + 2u == len) {
			/* Next byte is the last: NACK it. */
			wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_ACK);
		}
		buf[i] = (uint8_t)rd(dev, REG_DR);
	}

	stop(dev);
	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_ACK);
	return 0;
}

static int i2c_stm32_write_read(const struct device *dev, uint8_t addr, const uint8_t *wbuf,
				size_t wlen, uint8_t *rbuf, size_t rlen)
{
	int rc = i2c_stm32_write(dev, addr, wbuf, wlen);

	if (rc != 0)
		return rc;
	return i2c_stm32_read(dev, addr, rbuf, rlen);
}

static int i2c_stm32_probe(const struct device *dev, uint8_t addr)
{
	int rc;

	/* Quick: START + address + STOP, no data byte. */
	rc = i2c_stm32_start(dev, addr, false);
	if (rc != 0) {
		if (rc == -ENODEV)
			return -ENODEV;
		swreset(dev);
		return rc;
	}

	stop(dev);
	return 0;
}

/* ---------------- ops table --------------------------------------- */

const struct i2c_driver_ops i2c_stm32_driver_ops = {
	.write = i2c_stm32_write,
	.read = i2c_stm32_read,
	.write_read = i2c_stm32_write_read,
	.probe = i2c_stm32_probe,
};
