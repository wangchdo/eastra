/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF5340 IPC driver-private declarations
 *
 * Shared between the driver implementation (mailbox_nrf5340.c) and the
 * device-tree-generated instance code (mailbox_nrf5340_dt.c, rendered
 * from mailbox_nrf5340.dt.jinja2).  Not for general consumption:
 * consumers talk to instances through @c struct device and the
 * generic mailbox API in @c <eas/drivers/mailbox.h>.
 */

#ifndef EAS_DRIVERS_MAILBOX_NRF5340_PRV_H
#define EAS_DRIVERS_MAILBOX_NRF5340_PRV_H

#include <eas/device.h>
#include <eas/drivers/mailbox.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Number of IPC signal channels (nRF5340: 16). */
#define MAILBOX_NRFX_CHANNELS 16u

/** Immutable hardware descriptor for an IPC instance. */
struct mailbox_nrf5340_config {
	const char *name; /**< Device name string */
	uintptr_t base;   /**< MMIO base address */
	unsigned irq;     /**< NVIC external irq number */
};

/** Runtime state for an IPC instance. */
struct mailbox_nrf5340_data {
	mailbox_callback_t cb[MAILBOX_NRFX_CHANNELS];
	void *cb_arg[MAILBOX_NRFX_CHANNELS];
};

/**
 * Uniform device.init hook: programs the 1:1 send wiring, clears
 * latched events and registers the ISR.
 */
int mailbox_nrf5340_device_init(struct device *dev);

/**
 * @brief Declare one nRF5340 IPC instance.
 *
 * Expands to the config/data/device triple; DT-generated code emits
 * one per board.dts node.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define MAILBOX_NRFX_DEVICE_DEFINE(node, dev_name, ...)                        \
	static const struct mailbox_nrf5340_config node##_cfg = {__VA_ARGS__}; \
	static struct mailbox_nrf5340_data node##_data;                        \
	struct device node = {                                                 \
		.name = (dev_name),                                            \
		.api = &mailbox_nrf5340_ops,                                   \
		.config = &node##_cfg,                                         \
		.data = &node##_data,                                          \
		.init = mailbox_nrf5340_device_init,                           \
	}

extern const struct mailbox_driver_ops mailbox_nrf5340_ops;

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_MAILBOX_NRF5340_PRV_H */
