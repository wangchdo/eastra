/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 GPIO bit-bang I2C driver-private declarations
 */

#ifndef EAS_DRIVERS_I2C_STM32_SOFT_PRV_H
#define EAS_DRIVERS_I2C_STM32_SOFT_PRV_H

#include <eas/device.h>
#include <eas/drivers/i2c.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable descriptor for one bit-bang I2C instance. */
struct i2c_soft_stm32_config {
	const struct device *bank;     /**< GPIO bank of SCL (a DT_GPIO* macro) */
	const struct device *sda_bank; /**< GPIO bank of SDA, NULL = same as bank */
	unsigned int scl;              /**< SCL pin number (push-pull output)   */
	unsigned int sda;              /**< SDA pin number (open-drain output)  */
	unsigned int delay;            /**< Half-bit busy-loop iterations       */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct i2c_driver_ops i2c_soft_stm32_driver_ops;

/** Uniform device.init hook: configures the pins and releases the bus. */
int i2c_soft_stm32_device_init(struct device *dev);

/**
 * @brief Declare one bit-bang I2C instance.
 *
 * The driver is stateless; transactions run from a single caller
 * (the shell) so no locking is modeled.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define I2C_SOFT_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct i2c_soft_stm32_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                                \
		.name = (dev_name),                                           \
		.api = &i2c_soft_stm32_driver_ops,                            \
		.config = &node##_cfg,                                        \
		.data = NULL,                                                 \
		.init = i2c_soft_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_I2C_STM32_SOFT_PRV_H */
