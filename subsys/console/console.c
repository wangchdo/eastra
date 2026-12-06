/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel console front-end
 *
 * A thin singleton on top of @ref uart_stream: owns the static TX/RX
 * ring-buffer storage sized by CONFIG_CONSOLE_{PUTCHAR,GETCHAR}_BUFSIZE
 * and exposes the byte-stream read/write API the rest of the kernel
 * (shell, logging, ...) can call without knowing which UART is behind
 * it.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/arch.h>
#include <eas/config.h>
#include <eas/console.h>
#include <eas/device.h>
#include <eas/init.h>
#include <eas/mutex.h>
#include <eas/stream.h>

#include <generated/dt_devices.h>

static struct uart_stream console_stream;

static uint8_t console_rxbuf[CONFIG_CONSOLE_RX_BUFSIZE];
static uint8_t console_txbuf[CONFIG_CONSOLE_TX_BUFSIZE];

/* Serializes whole output lines between printk's polled UART
 * path and console_write()'s TX-ring path (see console.h). */
static struct eas_mutex console_line_mu;
static bool console_line_mu_ready;

void console_line_lock(void)
{
	if (console_line_mu_ready)
		eas_mutex_lock(&console_line_mu, EAS_MUTEX_WAIT_FOREVER);
}

void console_line_unlock(void)
{
	if (console_line_mu_ready)
		eas_mutex_unlock(&console_line_mu);
}

int console_init(const struct device *uart_dev)
{
	if (uart_dev == NULL)
		return -EINVAL;

	int ret = eas_mutex_init(&console_line_mu);

	if (ret == 0)
		console_line_mu_ready = true;

	ret = stream_init(&console_stream, uart_dev);
	if (ret != 0)
		return ret;

	ret = stream_set_txbuf(&console_stream, console_txbuf, sizeof(console_txbuf));
	if (ret != 0)
		return ret;

	ret = stream_set_rxbuf(&console_stream, console_rxbuf, sizeof(console_rxbuf));
	if (ret != 0)
		return ret;

	return 0;
}

ssize_t console_read(void *buf, size_t size)
{
	return stream_read(&console_stream, buf, size);
}

ssize_t console_poll(void *buf, size_t size)
{
	if (buf == NULL || size == 0)
		return 0;
	if (console_stream.rx_ringbuf.buffer == NULL)
		return -EINVAL;

	/* Same critical section as the ISR: peek the RX ring without
	 * waiting on the semaphore. */
	unsigned int key = arch_irq_lock();
	size_t got = ringbuf_get_data(&console_stream.rx_ringbuf, 0, buf, size, false);
	arch_irq_restore(key);

	return (ssize_t)got;
}

ssize_t console_write(void *buf, size_t size)
{
	return stream_write(&console_stream, buf, size);
}

/* EARLY-level auto-start (prio 10): after dt_init_early (prio 0)
 * has brought up every early DT instance -- including the console
 * UART -- wire the console subsystem (mutex, ring buffers, the
 * interrupt-driven RX/TX path) on top.  The boards used to call
 * this by hand at the end of eas_board_init(). */
static int console_early_init(void)
{
	return console_init(DT_CONSOLE);
}
EAS_SYS_INIT(console_early_init, EARLY, 10);
