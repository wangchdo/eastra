/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BCM2711 BSC I2C driver-private declarations
 *
 * Shared between the driver implementation (bcm2711_i2c.c) and the
 * device-tree-generated instance code (bcm2711_i2c_dt.c, rendered
 * from bcm2711_i2c.dt.jinja2).  Not installed for general
 * consumption: boards interact with instances through
 * @c struct device and the generated dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_BCM2711_I2C_PRV_H
#define EAS_DRIVERS_BCM2711_I2C_PRV_H

#include <eas/device.h>
#include <eas/drivers/i2c.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for a BSC instance. */
struct bcm2711_i2c_config {
	const char *name; /**< Device name string */
	uintptr_t base;   /**< MMIO base address  */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct i2c_driver_ops bcm2711_i2c_driver_ops;

/** Uniform device.init hook: disables the controller, clears status,
 * marks the device READY. */
int bcm2711_i2c_device_init(struct device *dev);

/**
 * @brief Declare one BSC I2C controller instance.
 *
 * The controller is stateless (purely polled), so no runtime data
 * slot is allocated.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define BCM2711_I2C_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct bcm2711_i2c_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                             \
		.name = (dev_name),                                        \
		.api = &bcm2711_i2c_driver_ops,                            \
		.config = &node##_cfg,                                     \
		.data = NULL,                                              \
		.init = bcm2711_i2c_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_BCM2711_I2C_PRV_H */
