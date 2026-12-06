/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ST480MC 3-axis magnetometer (I2C, command-coded protocol)
 *
 * Ported from the ALIENTEK Explorer reference driver to the eas
 * I2C API.  Unlike standard register-addressed sensors, the
 * ST480MC uses one-byte command codes:
 *
 *   0x4F  read measurement data (z, x, y, t)
 *   0x3F  trigger a single measurement
 *   0x50  read register
 *   0x60  write register
 *   0xF0  soft reset (read-length-1 triggers it)
 *
 * After a single-measure command the sensor needs ~15 ms of
 * internal conversion before data is available.
 *
 * Sensitivity: 667 LSB/gauss (X/Y), 400 LSB/gauss (Z).
 */

#include <string.h>

#include <eas/config.h>
#include <eas/drivers/i2c.h>
#include <eas/drivers/st480mc.h>
#include <eas/thread.h>

#define ST480MC_ADDR        0x0cu
#define ST480MC_RESET       0xf0u
#define ST480MC_READ_REG    0x50u
#define ST480MC_WRITE_REG   0x60u
#define ST480MC_READ_DATA   0x4fu
#define ST480MC_SINGLE_MODE 0x3fu

#define ST480MC_SENS_XY 667.0f /* LSB/gauss */
#define ST480MC_SENS_Z  400.0f

static const struct device *g_i2c;

/* Read @p len bytes starting at command byte @p cmd. */
static int read_n(uint8_t cmd, uint8_t *buf, size_t len)
{
	uint8_t wr = cmd;
	int rc;

	rc = i2c_write(g_i2c, ST480MC_ADDR, &wr, 1);
	if (rc != 0)
		return rc;
	return i2c_read(g_i2c, ST480MC_ADDR, buf, len);
}

int st480mc_init(const struct device *i2c)
{
	uint8_t status = 0xff;
	uint8_t res = 0xff;
	int retry = 10;

	if (i2c == NULL)
		return -EINVAL;
	g_i2c = i2c;

	/* Soft reset: read 1 byte from the reset command address.
	 * Retry until the sensor ACKs (it may need a few bus
	 * cycles after power-up). */
	while (retry-- > 0 && res != 0u) {
		res = (uint8_t)read_n(ST480MC_RESET, &status, 1);
		eas_thread_sleep(20);
	}
	return res;
}

int st480mc_read_gauss(const struct device *i2c, int *x, int *y, int *z)
{
	uint8_t trigger = ST480MC_SINGLE_MODE & 0xfeu;
	uint8_t buf[7] = {0};
	int rc;

	/* Trigger a single measurement, then wait for the internal
	 * conversion (~15 ms). */
	rc = i2c_write(i2c, ST480MC_ADDR, &trigger, 1);
	if (rc != 0)
		return rc;
	eas_thread_sleep(15);

	rc = read_n(ST480MC_READ_DATA & 0xfeu, buf, 7);
	if (rc != 0)
		return rc;

	if (buf[0] & 0x10u)
		return -1; /* conversion error flag */

	*x = (int16_t)(((uint16_t)buf[1] << 8) | buf[2]) * 1000 / (int)ST480MC_SENS_XY;
	*y = (int16_t)(((uint16_t)buf[3] << 8) | buf[4]) * 1000 / (int)ST480MC_SENS_Z;
	*z = (int16_t)(((uint16_t)buf[5] << 8) | buf[6]) * 1000 / (int)ST480MC_SENS_Z;
	return 0;
}

int st480mc_read_temp(const struct device *i2c, float *degc)
{
	uint8_t trigger = ST480MC_SINGLE_MODE;
	uint8_t buf[9] = {0};
	int rc;

	/* Trigger a single measurement (temperature rides along). */
	rc = i2c_write(i2c, ST480MC_ADDR, &trigger, 1);
	if (rc != 0)
		return rc;
	eas_thread_sleep(15);

	uint8_t cmd = ST480MC_READ_DATA;

	rc = i2c_write(i2c, ST480MC_ADDR, &cmd, 1);
	if (rc != 0)
		return rc;
	rc = i2c_read(i2c, ST480MC_ADDR, buf, 9);
	if (rc != 0)
		return rc;

	if (buf[0] & 0x10u)
		return -1;

	uint16_t raw = ((uint16_t)buf[1] << 8) | buf[2];

	*degc = ((float)raw - 46244.0f) / 45.2f + 25.0f;
	return 0;
}
