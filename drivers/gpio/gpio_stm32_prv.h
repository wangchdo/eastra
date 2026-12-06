/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 GPIO driver-private declarations
 *
 * Shared between the driver implementation (gpio_stm32.c) and the
 * device-tree-generated instance code (gpio_stm32_dt.c, rendered
 * from gpio_stm32.dt.jinja2).  Not installed for general
 * consumption: boards interact with instances through
 * @c struct device and the generated dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_GPIO_STM32_PRV_H
#define EAS_DRIVERS_GPIO_STM32_PRV_H

#include <eas/device.h>
#include <eas/drivers/gpio.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Pins per STM32 GPIO port (fixed by the hardware). */
#define GPIO_STM32_PINS_PER_PORT 16u

/** Immutable hardware descriptor for one GPIO port. */
struct gpio_stm32_config {
	const char *name; /**< Device name string */
	uintptr_t base;   /**< MMIO base address  */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct gpio_driver_ops gpio_stm32_driver_ops;

/**
 * @brief Declare one STM32 GPIO port instance.
 *
 * Expands to the config/device pair; DT-generated code emits one per
 * board.dts node (GPIOA..I).  The controller is stateless (no
 * runtime data), so no data slot is allocated.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define GPIO_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct gpio_stm32_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                            \
		.name = (dev_name),                                       \
		.api = &gpio_stm32_driver_ops,                            \
		.config = &node##_cfg,                                    \
		.data = NULL,                                             \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_GPIO_STM32_PRV_H */
