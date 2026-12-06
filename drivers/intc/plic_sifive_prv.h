/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief PLIC driver-private declarations
 *
 * Shared between the driver implementation (plic_sifive.c) and the
 * device-tree-generated instance code (plic_sifive_dt.c, rendered
 * from plic_sifive.dt.jinja2).  Not installed for general
 * consumption: the architecture port reaches the controller through
 * <eas/drivers/plic_sifive.h>.
 */

#ifndef EAS_DRIVERS_INTC_PLIC_SIFIVE_PRV_H
#define EAS_DRIVERS_INTC_PLIC_SIFIVE_PRV_H

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for a PLIC instance. */
struct plic_sifive_config {
	uintptr_t base; /**< The register block                         */
	uint32_t ndev;  /**< Number of external sources (riscv,ndev)    */
};

/** Uniform device.init hook: disables and de-prioritizes every
 *  source, masks the hart's threshold, marks the device READY, and
 *  makes it the controller the <eas/drivers/plic_sifive.h>
 *  interface acts on. */
int plic_sifive_device_init(struct device *dev);

/**
 * @brief Declare one PLIC instance.
 *
 * Expands to the config/device pair; DT-generated code emits one per
 * board.dts node.  @p ... is the brace initializer for struct
 * plic_sifive_config (variadic so commas inside the initializer
 * survive the macro).
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define PLIC_SIFIVE_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct plic_sifive_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                             \
		.name = (dev_name),                                        \
		.config = &node##_cfg,                                     \
		.init = plic_sifive_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_INTC_PLIC_SIFIVE_PRV_H */
