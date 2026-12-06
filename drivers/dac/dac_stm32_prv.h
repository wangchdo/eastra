/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 DAC driver-private declarations
 */

#ifndef EAS_DRIVERS_DAC_STM32_PRV_H
#define EAS_DRIVERS_DAC_STM32_PRV_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/dac.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One wired-up output: the DAC channel number (the pad is
 *  analog-muxed by the board's early pinctrl pass). */
struct dac_stm32_channel {
	uint8_t channel; /**< DAC channel number (1 or 2) */
};

/** Immutable per-instance descriptor. */
struct dac_stm32_config {
	uintptr_t base;   /**< DAC block base (DAC1: 0x40007400) */
	uint16_t vref_mv; /**< Analog reference for write_mv     */
	const struct dac_stm32_channel *channels;
	uint8_t num_channels;
};

/** Runtime state: the resolution chosen at setup per channel
 *  (0 = channel not yet set up, writes rejected). */
struct dac_stm32_data {
	uint8_t resolution[2];
};

/** Driver ops table; instances reference it from device.api. */
extern const struct dac_driver_ops dac_stm32_driver_ops;

/** Uniform device.init hook: gate-independent bring-up -- pin
 *  configuration (the RCC APB1 gate lives in the board's clock
 *  bring-up). */
int dac_stm32_device_init(struct device *dev);

/**
 * @brief Declare one STM32 DAC instance.
 */
#define DAC_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct dac_stm32_config node##_cfg = {__VA_ARGS__}; \
	static struct dac_stm32_data node##_data;                        \
	struct device node = {                                           \
		.name = (dev_name),                                      \
		.api = &dac_stm32_driver_ops,                            \
		.config = &node##_cfg,                                   \
		.data = &node##_data,                                    \
		.init = dac_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_DAC_STM32_PRV_H */
