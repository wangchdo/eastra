/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic device handle
 *
 * eastra models a peripheral as an opaque triple:
 *
 *   - @c api    Pointer to a subsystem-defined driver ops table
 *               (e.g. @c struct uart_driver_ops).  Its concrete type
 *               is known only to the subsystem wrappers.
 *
 *   - @c config Pointer to a driver-defined, immutable hardware
 *               descriptor (base address, IRQ, input clock, ...).
 *               Typically placed in .rodata.
 *
 *   - @c data   Pointer to driver-defined mutable runtime state
 *               (software FIFOs, callbacks, cached registers, ...).
 *
 * Subsystems downcast @c api to their own ops type.  Keeping the
 * three slots in the base structure means every subsystem (UART,
 * I2C, SPI, ...) can share a single @c struct device layout instead
 * of wrapping it in a subsystem-specific parent struct.
 *
 * Devices also carry a uniform @c init hook so generated bring-up
 * code can start any instance without knowing its driver type.
 */

#ifndef EAS_DEVICE_H
#define EAS_DEVICE_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Optional runtime state bits stored in @c device.state. */
#define EAS_DEVICE_STATE_READY (1u << 0)

struct device {
	const char *name;                /**< Human-readable identifier, e.g. "uart0". */
	const void *config;              /**< Driver-private immutable hw descriptor.  */
	const void *api;                 /**< Driver-private ops table (subsystem-typed). */
	void *data;                      /**< Driver-private mutable runtime state.    */
	int (*init)(struct device *dev); /**< Uniform bring-up hook. */
	uint8_t state;                   /**< EAS_DEVICE_STATE_* bits.                 */
};

/**
 * Uniform device bring-up hook.
 *
 * Programs the hardware from @c device.config and marks the device
 * READY on success.  Init is the one phase that mutates the device
 * handle itself (state bits, IRQ wiring), so it takes a plain
 * @c struct device * -- every other entry point keeps the device
 * const.  Drivers install the hook statically at declaration time;
 * the generated init sequence invokes it without knowing the driver
 * type.
 *
 * @param dev Device to bring up.
 * @retval 0       Success.
 * @retval -Errno  Negative errno on failure.
 */
typedef int (*device_init_fn_t)(struct device *dev);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DEVICE_H */
