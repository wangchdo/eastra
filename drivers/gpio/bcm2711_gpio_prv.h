/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BCM2711 GPIO driver-private declarations
 *
 * Shared between the driver implementation (bcm2711_gpio.c) and the
 * device-tree-generated instance code (bcm2711_gpio_dt.c, rendered
 * from bcm2711_gpio.dt.jinja2).  Not installed for general
 * consumption: boards interact with instances through
 * @c struct device and the generated dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_BCM2711_GPIO_PRV_H
#define EAS_DRIVERS_BCM2711_GPIO_PRV_H

#include <eas/device.h>
#include <eas/drivers/gpio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for the GPIO bank. */
struct bcm2711_gpio_config {
	const char *name; /**< Device name string */
	uintptr_t base;   /**< MMIO base address  */
	unsigned npins;   /**< Pins in the bank (58 on BCM2711) */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct gpio_driver_ops bcm2711_gpio_driver_ops;

/**
 * @brief Declare the GPIO bank instance.
 *
 * Expands to the config/device pair; DT-generated code emits one per
 * board.dts node.  The controller is stateless (no runtime data), so
 * no data slot is allocated.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define BCM2711_GPIO_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct bcm2711_gpio_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                              \
		.name = (dev_name),                                         \
		.api = &bcm2711_gpio_driver_ops,                            \
		.config = &node##_cfg,                                      \
		.data = NULL,                                               \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_BCM2711_GPIO_PRV_H */
