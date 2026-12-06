/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "i2c" shell command -- bus scan + device demos
 *
 * Scans slave addresses 0x08..0x77 with Quick probes and prints the
 * ACKing ones.  Then, when a well-known device answers, exercises a
 * real transaction:
 *
 *   - 0x50: 24Cxx EEPROM -- write one byte to address 0, ack-poll the
 *     internal write cycle, read it back and compare (AT24C02 on the
 *     Explorer board, I2C1).
 *   - 0x48: TMP105 temperature sensor -- select the temperature
 *     register and print milli-degC.  Built only with
 *     CONFIG_TEST_I2C_TMP105, for a board with one wired to the bus;
 *     off by default, since most boards have nothing at 0x48.
 */

#include <eas/config.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <eas/device.h>
#include <eas/drivers/i2c.h>

#include <generated/dt_devices.h>
#include <errno.h>
#include <stdint.h>
#include <string.h>

#define EEPROM_ADDR  0x50u /* AT24C02 EEPROM            */
#define SENSOR3_ADDR 0x12u /* 3-axis sensor (manual: ST480MC; ALIENTEK demo driver: QMA6100P) */
#define ES8388_ADDR  0x10u /* ES8388 audio codec (write-only control port) */

#if CONFIG_TEST_I2C_TMP105
#define TMP105_ADDR 0x48u /* TMP105 temperature sensor */
#endif

static void scan(const struct device *dev)
{
	printk("i2c scan 0x08..0x77:\n");

	unsigned found = 0;

	for (uint8_t addr = 0x08u; addr <= 0x77u; addr++) {
		int rc = i2c_probe(dev, addr);

		if (rc == 0) {
			printk("  0x%02x ACK\n", addr);
			found++;
		}
	}
	printk("  %u device(s)\n", found);
}

/** 24Cxx: write address+data in one transaction, poll for the end
 *  of the internal write cycle (device NACKs until done), read back
 *  and compare. */
static void eeprom_demo(const struct device *dev)
{
	uint8_t msg[2] = {0x00, 0xA5}; /* mem address 0, data */
	uint8_t val = 0;

	int rc = i2c_write(dev, EEPROM_ADDR, msg, sizeof(msg));

	if (rc != 0) {
		printk("eeprom: write failed (%d)\n", rc);
		return;
	}

	/* Acknowledge polling: tWR is ~5 ms worst case. */
	for (unsigned ms = 0; ms < 20u; ms += 2u) {
		rc = i2c_probe(dev, EEPROM_ADDR);
		if (rc == 0)
			break;
		eas_thread_sleep(2);
	}

	rc = i2c_write_read(dev, EEPROM_ADDR, &msg[0], 1u, &val, sizeof(val));
	if (rc != 0) {
		printk("eeprom: read back failed (%d)\n", rc);
		return;
	}

	if (val == msg[1])
		printk("eeprom 0x50: 0x%02x @0x%02x readback OK\n", val, msg[0]);
	else
		printk("eeprom 0x50: mismatch (read 0x%02x)\n", val);
}

/** ST480MC 3-axis magnetometer: read the product-ID register
 *  (0x00; empirically 0x90 on this board). */
static void st480mc_demo(const struct device *dev)
{
	uint8_t reg = 0x00; /* product/chip id */
	uint8_t id = 0;

	int rc = i2c_write_read(dev, SENSOR3_ADDR, &reg, sizeof(reg), &id, sizeof(id));

	if (rc != 0) {
		printk("st480mc: read failed (%d)\n", rc);
		return;
	}
	printk("st480mc 0x%02x: id 0x%02x\n", SENSOR3_ADDR, id);
}

/** ES8388 audio codec: the control port is write-only (no register
 *  readback), so presence is all a probe can show. */
static void es8388_demo(const struct device *dev)
{
	int rc = i2c_probe(dev, ES8388_ADDR);

	printk("es8388 0x%02x: %s (write-only control port)\n", ES8388_ADDR,
	       rc == 0 ? "present" : "no ACK");
}

/** TMP105: temperature register read (12-bit, 0.0625 degC/LSB). */
#if CONFIG_TEST_I2C_TMP105
static void tmp105_demo(const struct device *dev)
{
	uint8_t reg = 0x00; /* temperature register */
	uint8_t data[2] = {0};

	int rc = i2c_write_read(dev, TMP105_ADDR, &reg, sizeof(reg), data, sizeof(data));

	if (rc != 0) {
		printk("tmp105: read failed (%d)\n", rc);
		return;
	}

	int16_t raw = (int16_t)(((uint16_t)data[0] << 8) | data[1]);

	raw >>= 4;
	int milli_c = (int)raw * 625;

	printk("tmp105 0x48: %d.%04d degC\n", milli_c / 1000,
	       (milli_c < 0 ? -milli_c : milli_c) % 1000);
}
#endif

static void i2c_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	const struct device *dev = DT_I2C1;

	scan(dev);

	if (i2c_probe(dev, EEPROM_ADDR) == 0)
		eeprom_demo(dev);
	if (i2c_probe(dev, SENSOR3_ADDR) == 0)
		st480mc_demo(dev);
	if (i2c_probe(dev, ES8388_ADDR) == 0)
		es8388_demo(dev);
#if CONFIG_TEST_I2C_TMP105
	if (i2c_probe(dev, TMP105_ADDR) == 0)
		tmp105_demo(dev);
#endif
}

EAS_SHELL_CMD_ADD(i2c, i2c_cmd, "I2C: bus scan + device demo");
