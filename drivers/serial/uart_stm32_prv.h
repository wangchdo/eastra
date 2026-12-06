/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 USART driver-private declarations
 *
 * Shared between the driver implementation (uart_stm32.c) and the
 * device-tree-generated instance code (uart_stm32_dt.c, rendered
 * from uart_stm32.dt.jinja2).  Not installed for general
 * consumption: boards interact with instances through @c struct
 * device and the generated dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_UART_STM32_PRV_H
#define EAS_DRIVERS_UART_STM32_PRV_H

#include <eas/device.h>
#include <eas/drivers/uart.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for a USART instance. */
struct uart_stm32_config {
	const char *name;  /**< Device name string                    */
	uintptr_t base;    /**< MMIO base address                     */
	unsigned irq;      /**< NVIC external irq number (0 if unused) */
	uint32_t clk_hz;   /**< PCLK feeding the USART                */
	uint32_t baudrate; /**< Target line rate                      */
	uint8_t legacy;    /**< 1: F1-era register layout (SR/DR)     */

	/* DMA TX wiring (all three or none): the controller device
	 * and the stream/channel carrying the transmitter. */
	const struct device *dma; /**< DMA controller (NULL = no DMA TX) */
	uint8_t tx_stream;        /**< DMA stream index                  */
	uint8_t tx_channel;       /**< DMA channel select (CHSEL)        */

	/* DMA RX wiring (stream 0 = not wired): a circular stream
	 * capturing the receiver into a driver-side buffer, drained
	 * by polling (uart_rx_dma_poll).  For parts whose USART RX
	 * interrupt path is unreliable. */
	uint8_t rx_stream;
	uint8_t rx_channel;
};

/** Circularity-captured RX buffer: the DMA wraps around it in
 *  hardware; software drains by watching the remaining count. */
#define UART_STM32_RX_DMA_BUFSIZE 128u

/** Runtime state for a USART instance. */
struct uart_stm32_data {
	uart_irq_callback_t cb;
	void *user_data;
	uint8_t rx_dma_buf[UART_STM32_RX_DMA_BUFSIZE];
	uint32_t rx_dma_head; /**< Next unconsumed byte (software)      */
	bool rx_dma_started;
};

/** Driver ops table; instances reference it from device.api. */
extern const struct uart_driver_ops uart_stm32_driver_ops;

/**
 * Uniform device.init hook: programs the line (assuming the board
 * already enabled the peripheral clock in RCC), marks the device
 * READY and registers the ISR if the instance has an interrupt
 * line.
 */
int uart_stm32_device_init(struct device *dev);

/**
 * @brief Declare one STM32 USART instance.
 *
 * Expands to the config/data/device triple; DT-generated code emits
 * one per board.dts node.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define UART_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct uart_stm32_config node##_cfg = {__VA_ARGS__}; \
	static struct uart_stm32_data node##_data;                        \
	struct device node = {                                            \
		.name = (dev_name),                                       \
		.api = &uart_stm32_driver_ops,                            \
		.config = &node##_cfg,                                    \
		.data = &node##_data,                                     \
		.init = uart_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_UART_STM32_PRV_H */
