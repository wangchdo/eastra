/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Generic UART console-selection hook
 *
 * Owns the console device used by arch_putc(), the
 * architecture-independent early output path used by printk and trap
 * reporting.  The per-op dispatchers live as header-inline wrappers
 * in <eas/drivers/uart.h>; this file holds only the stateful bits
 * that cannot be inlined (a global pointer plus the putc shim).
 */

#include <eas/device.h>
#include <eas/drivers/uart.h>

/* Console device used by arch_putc(); selected by the board via
 * uart_console_set() right after early bring-up. */
static const struct device *g_console_uart;

void uart_console_set(const struct device *dev)
{
	g_console_uart = dev;
}

void arch_putc(char c)
{
	if (g_console_uart != NULL)
		uart_poll_send(g_console_uart, c);
}
