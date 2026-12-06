/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 DMA driver-private declarations
 */

#ifndef EAS_DRIVERS_DMA_STM32_PRV_H
#define EAS_DRIVERS_DMA_STM32_PRV_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/dma.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DMA_STM32_STREAMS 8u

/** Immutable per-instance descriptor. */
struct dma_stm32_config {
	uintptr_t base;                  /**< Controller base   */
	uint8_t irqs[DMA_STM32_STREAMS]; /**< Per-stream NVIC lines */
};

/** Per-stream runtime state (the callback registered via dma_config). */
struct dma_stm32_data {
	struct {
		dma_callback_t callback;
		void *user_data;
		bool configured;
	} stream[DMA_STM32_STREAMS];
};

/** Driver ops table; instances reference it from device.api. */
extern const struct dma_driver_ops dma_stm32_driver_ops;

/** Uniform device.init hook: attach the per-stream IRQ handlers. */
int dma_stm32_device_init(struct device *dev);

/**
 * @brief Declare one STM32 DMA controller instance.
 */
#define DMA_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct dma_stm32_config node##_cfg = {__VA_ARGS__}; \
	static struct dma_stm32_data node##_data;                        \
	struct device node = {                                           \
		.name = (dev_name),                                      \
		.api = &dma_stm32_driver_ops,                            \
		.config = &node##_cfg,                                   \
		.data = &node##_data,                                    \
		.init = dma_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_DMA_STM32_PRV_H */
