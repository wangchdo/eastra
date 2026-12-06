/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GIC-400 driver-private declarations
 *
 * Shared between the driver implementation (gic_v2.c) and the
 * device-tree-generated instance code (gic_v2_dt.c, rendered from
 * gic_v2.dt.jinja2).  Not installed for general consumption: the
 * architecture port reaches the controller through <eas/drivers/gic_v2.h>.
 */

#ifndef EAS_DRIVERS_INTC_GIC_V2_PRV_H
#define EAS_DRIVERS_INTC_GIC_V2_PRV_H

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for a GIC-400 instance. */
struct gic_v2_config {
	uintptr_t dist_base; /**< GICD: the distributor              */
	uintptr_t cpu_base;  /**< GICC: the CPU interface             */
};

/** Uniform device.init hook: quiesces and configures both halves of
 *  the controller, marks it READY, and makes it the controller the
 *  <eas/drivers/gic_v2.h> interface acts on. */
int gic_v2_device_init(struct device *dev);

/**
 * @brief Declare one GIC-400 instance.
 *
 * Expands to the config/device pair; DT-generated code emits one per
 * board.dts node.  @p ... is the brace initializer for struct
 * gic_v2_config (variadic so commas inside the initializer survive
 * the macro).
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define GIC_V2_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct gic_v2_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                        \
		.name = (dev_name),                                   \
		.config = &node##_cfg,                                \
		.init = gic_v2_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_INTC_GIC_V2_PRV_H */
