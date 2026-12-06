/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 SDIO driver-private declarations
 */

#ifndef EAS_DRIVERS_SD_SPI_PRV_H
#define EAS_DRIVERS_SD_SPI_PRV_H

#include <stdint.h>

#include <eas/device.h>
#include <eas/sd/sd.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable per-instance descriptor: the four bus signals. */
struct sd_spi_config {
	const struct device *clk_bank; /**< SCK pin bank   */
	uint8_t clk_pin;
	const struct device *mosi_bank; /**< CMD pin bank   */
	uint8_t mosi_pin;
	const struct device *miso_bank; /**< DAT0 pin bank  */
	uint8_t miso_pin;
	const struct device *cs_bank; /**< DAT3 pin bank  */
	uint8_t cs_pin;
};

/** Runtime state: bit timing + the fast-path register shadow. */
struct sd_spi_data {
	/** Idle loops per half bit (0 = full GPIO speed, ~2-4 MHz). */
	unsigned half_delay;

	/** Direct-register fast path, armed in set_clock() when every
	 * pin's bank exposes its MMIO base (gpio_reg_base): the
	 * per-bit gpio API calls are the transfer bottleneck (five
	 * indirect calls per bit), and bulk card reads (a font-bin
	 * loader scanning a glyph table) pay it megabytes at a time.
	 * The layout behind the bases is the STM32 GPIO block: BSRR
	 * at +0x18 (set in bits 0-15, reset in 16-31), IDR at +0x10.
	 * The nop paddings in spi_byte() honor the card's SPI-mode-0
	 * timing (MISO launches within ~50 ns of the clock edge;
	 * both half periods stay well over the 10 ns minimums). */
	bool fast;
	volatile uint32_t *mosi_bsrr;
	uint32_t mosi_set, mosi_reset;
	volatile uint32_t *clk_bsrr;
	uint32_t clk_set, clk_reset;
	volatile uint32_t *miso_idr;
	uint32_t miso_mask;
	volatile uint32_t *cs_bsrr;
	uint32_t cs_set, cs_reset;
};

/** Driver ops table; instances reference it from device.api. */
extern const struct sd_host_ops sd_spi_host_ops;

/** Uniform device.init hook: the bit-timing default.  The pins
 *  are claimed per session in set_clock(). */
int sd_spi_device_init(struct device *dev);

/**
 * @brief Declare one bit-bang SPI-mode SD host instance.
 */
#define SD_SPI_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct sd_spi_config node##_cfg = {__VA_ARGS__}; \
	static struct sd_spi_data node##_data;                        \
	struct device node = {                                        \
		.name = (dev_name),                                   \
		.api = &sd_spi_host_ops,                              \
		.config = &node##_cfg,                                \
		.data = &node##_data,                                 \
		.init = sd_spi_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_SD_SPI_PRV_H */
