/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GPIO keys driver-private declarations
 */

#ifndef EAS_DRIVERS_GPIO_KEYS_PRV_H
#define EAS_DRIVERS_GPIO_KEYS_PRV_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/input.h>
#include <eas/work.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One button: the GPIO it reads and the wiring polarity. */
struct gpio_keys_button {
	const struct device *port; /**< GPIO bank device (DT_GPIOx)  */
	uint8_t pin;               /**< Pin number within the bank   */
	bool active_low;           /**< true: pressed reads low      */
};

/** Immutable per-instance descriptor. */
struct gpio_keys_config {
	const struct gpio_keys_button *buttons; /**< Button table     */
	uint8_t num_buttons;                    /**< Table length     */
};

/** Runtime state: one self-rescheduling delayed work for the
 *  instance and per-button debounce state.  The DEVICE_DEFINE
 *  macro instantiates this struct, so every field the driver
 *  accesses through dev->data must live here. */
struct gpio_keys_data {
	struct eas_dwork dwork;
	/** Confirmed (debounced, normalized) level: 0 or 1. */
	int8_t level[CONFIG_GPIO_KEYS_MAX_BUTTONS];
	/** Raw level sampled at the previous poll: 0/1, or -1 when
	 *  the previous sample agreed with @c level (no pending
	 *  change).  A sample differing from @c level parks its
	 *  value here; the NEXT poll confirms or rejects it. */
	int8_t pending[CONFIG_GPIO_KEYS_MAX_BUTTONS];
};

/** Driver ops table; instances reference it from device.api. */
extern const struct input_driver_ops gpio_keys_driver_ops;

/** Uniform device.init hook: configures the pins, latches the
 *  initial levels, arms the scan work. */
int gpio_keys_device_init(struct device *dev);

/**
 * @brief Declare one gpio-keys instance.
 */
#define GPIO_KEYS_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct gpio_keys_config node##_cfg = {__VA_ARGS__}; \
	static struct gpio_keys_data node##_data;                        \
	struct device node = {                                           \
		.name = (dev_name),                                      \
		.api = &gpio_keys_driver_ops,                            \
		.config = &node##_cfg,                                   \
		.data = &node##_data,                                    \
		.init = gpio_keys_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_GPIO_KEYS_PRV_H */
