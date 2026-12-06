/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief BCM2711 SPI0 driver-private declarations
 *
 * Shared between the driver implementation (bcm2711_spi.c) and the
 * device-tree-generated instance code (bcm2711_spi_dt.c, rendered
 * from bcm2711_spi.dt.jinja2).  Not installed for general
 * consumption: boards interact with instances through
 * @c struct device and the generated dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_BCM2711_SPI_PRV_H
#define EAS_DRIVERS_BCM2711_SPI_PRV_H

#include <eas/device.h>
#include <eas/drivers/spi.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for the SPI0 instance. */
struct bcm2711_spi_config {
	const char *name; /**< Device name string                     */
	uintptr_t base;   /**< MMIO base address                      */
	uint32_t clk_hz;  /**< Core clock feeding the divider         */
};

/** Runtime state for the SPI instance. */
struct bcm2711_spi_data {
	uint32_t cs_shadow; /**< Cached CS value (mode bits)          */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct spi_driver_ops bcm2711_spi_driver_ops;

/** Uniform device.init hook: parks the controller (TA=0) and clears
 * both FIFOs. */
int bcm2711_spi_device_init(struct device *dev);

/**
 * @brief Declare the SPI0 instance.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define BCM2711_SPI_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct bcm2711_spi_config node##_cfg = {__VA_ARGS__}; \
	static struct bcm2711_spi_data node##_data;                        \
	struct device node = {                                             \
		.name = (dev_name),                                        \
		.api = &bcm2711_spi_driver_ops,                            \
		.config = &node##_cfg,                                     \
		.data = &node##_data,                                      \
		.init = bcm2711_spi_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_BCM2711_SPI_PRV_H */
