/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 I2C driver-private declarations
 *
 * Shared between the driver implementation (i2c_stm32.c) and the
 * device-tree-generated instance code (i2c_stm32_dt.c, rendered from
 * i2c_stm32.dt.jinja2).  Not installed for general consumption.
 */

#ifndef EAS_DRIVERS_I2C_STM32_PRV_H
#define EAS_DRIVERS_I2C_STM32_PRV_H

#include <eas/device.h>
#include <eas/drivers/i2c.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for one I2C instance. */
struct i2c_stm32_config {
	uintptr_t base;    /**< MMIO base (I2C1 at 0x40005400)          */
	unsigned int scl;  /**< Target SCL rate, Hz (<= 100k standard)  */
	unsigned int pclk; /**< Peripheral input clock (PCLK1), Hz      */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct i2c_driver_ops i2c_stm32_driver_ops;

/** Uniform device.init hook: resets and enables the controller. */
int i2c_stm32_device_init(struct device *dev);

/**
 * @brief Declare one I2C instance.
 *
 * The driver is purely polled and stateless, so no runtime data
 * slot is allocated.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define I2C_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct i2c_stm32_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                           \
		.name = (dev_name),                                      \
		.api = &i2c_stm32_driver_ops,                            \
		.config = &node##_cfg,                                   \
		.data = NULL,                                            \
		.init = i2c_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_I2C_STM32_PRV_H */
