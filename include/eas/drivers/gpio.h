/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic GPIO driver API
 *
 * A minimal pin-level GPIO abstraction in the style of the UART one:
 * drivers publish a @c gpio_driver_ops table in @c device.api and
 * consumers speak only to @c struct device.  A controller instance
 * owns a bank of pins numbered 0..N-1 (the numbering is defined by
 * the hardware -- for the BCM2711 GPIO bank, pins 0..57).
 *
 * Pin modes model the three things a pin can be configured for:
 *
 *   - @ref GPIO_DIR_INPUT  high-impedance input
 *   - @ref GPIO_DIR_OUTPUT push-pull output
 *   - an alternate function (ALT0..ALT5 on the BCM2711), passed as
 *     @c GPIO_ALT(n).  What an ALT connects to is purely board-level
 *     wiring (e.g. ALT0 routes some pins to a peripheral); the
 *     driver only stores the function select.
 *
 * All wrappers are header-inline so callers need not link against a
 * driver library; missing ops return @c -ENOSYS.
 */

#ifndef EAS_DRIVERS_GPIO_H
#define EAS_DRIVERS_GPIO_H

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Pin direction / function-select values. */
enum gpio_mode {
	GPIO_DIR_INPUT = 0,  /**< High-impedance input.              */
	GPIO_DIR_OUTPUT = 1, /**< Push-pull output.                  */
	GPIO_ALT0 = 4,       /**< Alternate function 0 (peripheral). */
	GPIO_ALT1 = 5,       /**< Alternate function 1.              */
	GPIO_ALT2 = 6,       /**< Alternate function 2.              */
	GPIO_ALT3 = 7,       /**< Alternate function 3.              */
	GPIO_ALT4 = 3,       /**< Alternate function 4.              */
	GPIO_ALT5 = 2,       /**< Alternate function 5.              */
	/** Analog (ADC/DAC) input: drivers with an analog mode
	 *  disconnect the digital input/output entirely (STM32
	 *  MODER = 11); controllers without the concept reject the
	 *  mode. */
	GPIO_DIR_ANALOG = 24,
};

/**
 * Pin function-select encoding, two families:
 *
 *  - Controllers whose hardware function-select field takes one of a
 *    handful of raw values (the BCM2711: GPIO_DIR_* / GPIO_ALT0..5
 *    carry the GPFSEL encoding directly).
 *  - Controllers with a separate wide alternate-function number (the
 *    STM32: AF0..AF15 live in their own register field), which take
 *    @c GPIO_ALT(n).
 *
 * The ALT base keeps the encodings disjoint: GPIO_ALT(n) evaluates
 * to 8..23, which never collides with the raw GPFSEL values 0..7,
 * and @ref GPIO_DIR_ANALOG (24) sits past the whole ALT range.
 */
#define GPIO_ALT_MODE_BASE 8

/** @brief Alternate function @p n (0..15) on controllers with a wide AF number. */
#define GPIO_ALT(n) ((enum gpio_mode)(GPIO_ALT_MODE_BASE + (unsigned)(n)))

/** Pull-up / pull-down selection. */
enum gpio_pull {
	GPIO_PULL_NONE = 0, /**< No pull resistor.  */
	GPIO_PULL_UP = 1,   /**< Weak pull-up.      */
	GPIO_PULL_DOWN = 2, /**< Weak pull-down.    */
};

/**
 * Output slew rate, for controllers with a per-pin speed field (the
 * STM32 OSPEEDR: the values below carry its 2-bit encoding
 * verbatim).  Applies to output and alternate-function modes; until
 * gpio_set_speed() is called the pin stays at the controller reset
 * default (low).  Controllers without the concept (BCM2711) leave
 * the hook NULL and the wrapper returns @c -ENOSYS.
 */
enum gpio_speed {
	GPIO_SPEED_LOW = 0,       /**< Low slew, reset default.        */
	GPIO_SPEED_MEDIUM = 1,    /**< Medium slew.                    */
	GPIO_SPEED_HIGH = 2,      /**< Fast slew.                      */
	GPIO_SPEED_VERY_HIGH = 3, /**< Maximum slew (50 MHz-class I/O). */
};

/**
 * Driver ops table.  The generic wrappers return @c -ENOSYS when a
 * hook is @c NULL.
 */
struct gpio_driver_ops {
	/** Configure one pin: function and pull resistor. */
	int (*config)(const struct device *dev, unsigned pin, enum gpio_mode mode,
		      enum gpio_pull pull);

	/**
	 * @brief Select open-drain output for a pin (optional).
	 *
	 * Meaningful only on controllers with a per-pin output-type
	 * register (STM32 OTYPER): I2C and similar wired-AND buses
	 * need it.  Controllers without the concept (BCM2711) leave
	 * the hook NULL; the wrapper returns @c -ENOSYS.
	 */
	int (*set_open_drain)(const struct device *dev, unsigned pin, bool od);

	/**
	 * @brief Set the output slew rate of one pin (optional).
	 *
	 * Meaningful only on controllers with a per-pin speed field
	 * (STM32 OSPEEDR); it applies to output and alternate-function
	 * modes.  Controllers without the concept (BCM2711) leave the
	 * hook NULL; the wrapper returns @c -ENOSYS.
	 */
	int (*set_speed)(const struct device *dev, unsigned pin, enum gpio_speed speed);

	/** Drive an output pin to @p value (no effect on inputs). */
	int (*set)(const struct device *dev, unsigned pin, bool value);

	/** Sample a pin level. @return 0/1, or a negative errno. */
	int (*get)(const struct device *dev, unsigned pin);

	/**
	 * @brief Return the bank's MMIO register-block base (optional).
	 *
	 * Serves hosts that bit-bang a protocol on GPIO pins and want
	 * a direct register fast path (e.g. an SD card over bit-bang
	 * SPI writing BSRR instead of per-bit API calls).  The layout
	 * behind the base stays controller-specific; controllers
	 * without an MMIO block leave the hook NULL.
	 */
	int (*reg_base)(const struct device *dev, uintptr_t *base);
};

/** Fetch the GPIO ops table attached to a device (NULL-safe). */
static inline const struct gpio_driver_ops *gpio_ops(const struct device *dev)
{
	return dev ? (const struct gpio_driver_ops *)dev->api : NULL;
}

/**
 * @brief Configure a pin's function and pull resistor.
 *
 * Calling this on a pin that is in use by another peripheral (e.g.
 * the console UART's pins) breaks that peripheral -- pin muxing is
 * exclusive by nature.
 */
static inline int gpio_config(const struct device *dev, unsigned pin, enum gpio_mode mode,
			      enum gpio_pull pull)
{
	const struct gpio_driver_ops *ops = gpio_ops(dev);
	if (ops == NULL || ops->config == NULL)
		return -ENOSYS;
	return ops->config(dev, pin, mode, pull);
}

/**
 * @brief Select open-drain output for a pin (where supported).
 * @return 0, or -ENOSYS when the controller has no output-type concept.
 */
static inline int gpio_set_open_drain(const struct device *dev, unsigned pin, bool od)
{
	const struct gpio_driver_ops *ops = gpio_ops(dev);
	if (ops == NULL || ops->set_open_drain == NULL)
		return -ENOSYS;
	return ops->set_open_drain(dev, pin, od);
}

/**
 * @brief Set the output slew rate of a pin (where supported).
 * @return 0, or @c -ENOSYS when the controller has no speed concept.
 */
static inline int gpio_set_speed(const struct device *dev, unsigned pin, enum gpio_speed speed)
{
	const struct gpio_driver_ops *ops = gpio_ops(dev);
	if (ops == NULL || ops->set_speed == NULL)
		return -ENOSYS;
	return ops->set_speed(dev, pin, speed);
}

/** @brief Drive an output pin. */
static inline int gpio_set(const struct device *dev, unsigned pin, bool value)
{
	const struct gpio_driver_ops *ops = gpio_ops(dev);
	if (ops == NULL || ops->set == NULL)
		return -ENOSYS;
	return ops->set(dev, pin, value);
}

/**
 * @brief Sample a pin level.
 * @return 0 (low) or 1 (high), or a negative errno.
 */
static inline int gpio_get(const struct device *dev, unsigned pin)
{
	const struct gpio_driver_ops *ops = gpio_ops(dev);
	if (ops == NULL || ops->get == NULL)
		return -ENOSYS;
	return ops->get(dev, pin);
}

/**
 * @brief Get the bank's MMIO register-block base (where supported).
 * @return 0 and @c *base set, or @c -ENOSYS when the controller
 *         exposes no MMIO block.
 */
static inline int gpio_reg_base(const struct device *dev, uintptr_t *base)
{
	const struct gpio_driver_ops *ops = gpio_ops(dev);
	if (ops == NULL || ops->reg_base == NULL)
		return -ENOSYS;
	return ops->reg_base(dev, base);
}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_GPIO_H */
