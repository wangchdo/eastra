/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 SDIO driver-private declarations
 */

#ifndef EAS_DRIVERS_SDIO_STM32_PRV_H
#define EAS_DRIVERS_SDIO_STM32_PRV_H

#include <stdint.h>

#include <eas/device.h>
#include <eas/drivers/pinctrl.h>
#include <eas/sd/sd.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable per-instance descriptor. */
struct sdio_stm32_config {
	uintptr_t base; /**< SDIO block base (0x40012c00) */
	/** SDIOCLK fed to the divider (the 48 MHz PLLQ output). */
	uint32_t clock_hz;
	const struct pinctrl_group *pins; /**< DT pin group (pinctrl-0), re-applied per session */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct sd_host_ops sdio_stm32_host_ops;

/** Uniform device.init hook: register defaults (card clock
 *  divided for identification, interrupts masked, interface
 *  unpowered).  The RCC APB2 gate lives in the board's clock
 *  bring-up. */
int sdio_stm32_device_init(struct device *dev);

/**
 * @brief Declare one STM32 SDIO instance.
 */
#define SDIO_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct sdio_stm32_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                            \
		.name = (dev_name),                                       \
		.api = &sdio_stm32_host_ops,                              \
		.config = &node##_cfg,                                    \
		.init = sdio_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_SDIO_STM32_PRV_H */
