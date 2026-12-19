/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EAS_UART_TC3XX_PRV_H
#define EAS_UART_TC3XX_PRV_H
#include <eas/drivers/uart.h>
struct uart_tc3xx_config {
	uintptr_t base;
	uint32_t baudrate;
	uint32_t clock_frequency;
	uintptr_t pinmux_reg;
	uint8_t tx_pin;
	uint8_t rx_pin;
	uint8_t tx_mode;
	uint8_t rx_mode;
};
extern const struct uart_driver_ops uart_tc3xx_driver_ops;
int uart_tc3xx_device_init(struct device *dev);
#define UART_TC3XX_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct uart_tc3xx_config node##_cfg = {__VA_ARGS__}; \
	struct device node = {                                            \
		.name = (dev_name),                                       \
		.api = &uart_tc3xx_driver_ops,                            \
		.config = &node##_cfg,                                    \
		.init = uart_tc3xx_device_init,                           \
	}
#endif
