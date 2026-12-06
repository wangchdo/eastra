/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QMA6100P 3-axis accelerometer (I2C, 7-bit address 0x12)
 *
 * Ported from the ALIENTEK Explorer V3.5 reference driver to the
 * eas I2C API.  +-8 g range, 100 Hz ODR, 12-bit left-justified
 * samples (>> 2, 1024 LSB/g at this range).
 */

#include <eas/config.h>
#include <eas/drivers/i2c.h>
#include <eas/drivers/qma6100p.h>
#include <eas/thread.h>

/* Registers */
#define QMA6100P_REG_CHIP_ID      0x00u
#define QMA6100P_REG_XOUTL        0x01u
#define QMA6100P_REG_POWER_MANAGE 0x11u
#define QMA6100P_REG_RANGE        0x0fu
#define QMA6100P_REG_RESET        0x36u

#define QMA6100P_ADDR      0x12u
#define QMA6100P_CHIP_ID   0x90u
#define QMA6100P_RESET     0xb6u
#define QMA6100P_RESET_END 0x00u
#define QMA6100P_RANGE_8G  0x04u
#define QMA6100P_MCLK_ON   0x84u /* MCLK 51.2 kHz + enable bit */

static const struct device *g_i2c;

static int reg_write(uint8_t reg, uint8_t val)
{
	uint8_t buf[2] = {reg, val};

	return i2c_write(g_i2c, QMA6100P_ADDR, buf, sizeof(buf));
}

static int reg_read(uint8_t reg, uint8_t *buf, size_t len)
{
	return i2c_write_read(g_i2c, QMA6100P_ADDR, &reg, sizeof(reg), buf, len);
}

int qma6100p_init(const struct device *i2c)
{
	uint8_t id = 0;

	if (i2c == NULL)
		return -EINVAL;
	g_i2c = i2c;

	if (reg_read(QMA6100P_REG_CHIP_ID, &id, 1) != 0)
		return -1;

	/* Soft reset per the datasheet's initial sequence (6.3). */
	reg_write(QMA6100P_REG_RESET, QMA6100P_RESET);
	eas_thread_sleep(5);
	reg_write(QMA6100P_REG_RESET, QMA6100P_RESET_END);
	eas_thread_sleep(10);

	/* Board bring-up sequence (ALIENTEK reference driver). */
	reg_write(0x11u, 0x80u);
	reg_write(0x11u, 0x84u);
	reg_write(0x4au, 0x20u);
	reg_write(0x56u, 0x01u);
	reg_write(0x5fu, 0x80u);
	eas_thread_sleep(1);
	reg_write(0x5fu, 0x00u);
	eas_thread_sleep(10);

	reg_write(QMA6100P_REG_RANGE, QMA6100P_RANGE_8G);
	reg_write(0x10u, 0x00u); /* ODR 100 Hz */
	reg_write(QMA6100P_REG_POWER_MANAGE, QMA6100P_MCLK_ON);

	/* Verify the chip ID again after the reset. */
	if (reg_read(QMA6100P_REG_CHIP_ID, &id, 1) != 0 || id != QMA6100P_CHIP_ID)
		return -1;
	return 0;
}

int qma6100p_read_g(const struct device *i2c, float g[3])
{
	uint8_t reg = QMA6100P_REG_XOUTL;
	uint8_t raw[6];

	if (i2c_write_read(i2c, QMA6100P_ADDR, &reg, sizeof(reg), raw, sizeof(raw)) != 0)
		return -1;

	/* 12-bit left-justified: keep the top 14 bits, sign-extend
	 * via the int16 cast, then scale 1024 LSB/g. */
	for (unsigned int i = 0; i < 3u; i++) {
		int16_t v =
			(int16_t)(((uint16_t)raw[2 * i + 1] << 8) | (uint16_t)(raw[2 * i] & 0xfcu));

		g[i] = (float)(v >> 2) / 1024.0f;
	}
	return 0;
}
