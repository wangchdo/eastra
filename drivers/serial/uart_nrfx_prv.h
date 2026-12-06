/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF UARTE driver-private declarations
 *
 * Shared between the driver implementation (uart_nrfx.c) and the
 * device-tree-generated instance code (uart_nrfx_dt.c, rendered
 * from uart_nrfx.dt.jinja2).  Not installed for general
 * consumption: boards interact with instances through @c struct
 * device and the generated dt_devices.h macros.
 */

#ifndef EAS_DRIVERS_UART_NRFX_PRV_H
#define EAS_DRIVERS_UART_NRFX_PRV_H

#include <eas/device.h>
#include <eas/drivers/uart.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Immutable hardware descriptor for a UARTE instance. */
struct uart_nrfx_config {
	const char *name;  /**< Device name string                   */
	uintptr_t base;    /**< MMIO base address                    */
	unsigned irq;      /**< NVIC external irq number             */
	uint32_t baudrate; /**< Target line rate                     */
	int tx_pin;        /**< Global nRF pin (P0.n = n, P1.n = 32+n) */
	int rx_pin;        /**< Global nRF pin                       */
	int rts_pin;       /**< Global nRF pin, -1 = flow control off */
	int cts_pin;       /**< Global nRF pin, -1 = flow control off */
};

/** RX latch ring: the ISR moves every byte out of the single-byte
 *  EasyDMA capture buffer into this ring before the line can
 *  overwrite it; polled and interrupt consumers drain the same
 *  ring.  Power of two. */
#define UART_NRFX_RX_RING 128u

/** TX staging buffer: one DMA chunk.  Sized to absorb a stream ISR
 *  burst (stream.c shuttles at most 32 bytes per drain turn). */
#define UART_NRFX_TX_CHUNK 32u

/** Runtime state for a UARTE instance. */
struct uart_nrfx_data {
	uart_irq_callback_t cb;
	void *user_data;

	/** Single-byte EasyDMA capture target (must live in Data
	 *  RAM; the ENDRX_STARTRX shortcut keeps re-arming it). */
	uint8_t rx_byte;

	uint8_t rx_ring[UART_NRFX_RX_RING];
	volatile uint8_t rx_head; /**< Written by the ISR             */
	uint8_t rx_tail;          /**< Drained by the consumer        */

	/** TX EasyDMA staging for one chunk. */
	uint8_t tx_stage[UART_NRFX_TX_CHUNK];

	/** TX EasyDMA is streaming the staging buffer.  Guarded by
	 *  the IRQ lock discipline: set only with interrupts
	 *  masked. */
	volatile bool tx_busy;
};

/** Driver ops table; instances reference it from device.api. */
extern const struct uart_driver_ops uart_nrfx_driver_ops;

/**
 * Uniform device.init hook: muxes the PSEL pins, programs the line,
 * arms the single-byte RX capture with its auto-restart shortcut,
 * enables the peripheral and registers the ISR.
 */
int uart_nrfx_device_init(struct device *dev);

/**
 * @brief Declare one nRF UARTE instance.
 *
 * Expands to the config/data/device triple; DT-generated code emits
 * one per board.dts node.
 *
 * @param node  Symbol base; the @c struct device is named @p node.
 */
#define UART_NRFX_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct uart_nrfx_config node##_cfg = {__VA_ARGS__}; \
	static struct uart_nrfx_data node##_data;                        \
	struct device node = {                                           \
		.name = (dev_name),                                      \
		.api = &uart_nrfx_driver_ops,                            \
		.config = &node##_cfg,                                   \
		.data = &node##_data,                                    \
		.init = uart_nrfx_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_UART_NRFX_PRV_H */
