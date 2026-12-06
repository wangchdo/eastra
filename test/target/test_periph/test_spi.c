/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "spi" shell command -- exercise the SPI0 driver
 *
 * Clocks a small buffer through SPI0 in mode 0 and prints what came
 * back.  On QEMU's raspi4b the received bytes are always 0x00 by
 * construction: the model never asserts chip-select, so an attached
 * slave (if any) stays silent and the wire idles low -- the command
 * still walks the full register protocol (CLK divider, mode bits,
 * TA handshake, TXD/RXD/DONE polling).
 */

#include <eas/config.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#include <eas/device.h>
#include <eas/drivers/spi.h>

#include <generated/dt_devices.h>
#include <errno.h>
#include <stdint.h>

static void spi_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	const struct device *dev = DT_SPI0;

	static const struct spi_config cfg = {
		.max_hz = 1000000, /* 1 MHz (QEMU stores the divider, no timing) */
		.mode = SPI_MODE_0,
	};

	int rc = spi_configure(dev, &cfg);
	if (rc != 0) {
		printk("configure failed: %d\n", rc);
		return;
	}

	static const uint8_t tx[8] = {0x9f, 0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07};
	uint8_t rx[sizeof(tx)];

	rc = spi_transceive(dev, tx, rx, sizeof(tx));
	if (rc != 0) {
		printk("transceive failed: %d\n", rc);
		return;
	}

	printk("tx:");
	for (size_t i = 0; i < sizeof(tx); i++)
		printk(" %02x", tx[i]);
	printk("\nrx:");
	for (size_t i = 0; i < sizeof(rx); i++)
		printk(" %02x", rx[i]);
	printk("\n(%zu bytes exchanged)\n", sizeof(tx));
}

EAS_SHELL_CMD_ADD(spi, spi_cmd, "SPI: 8-byte mode-0 transfer on SPI0");
