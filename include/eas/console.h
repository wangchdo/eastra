/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_CONSOLE_H
#define EAS_CONSOLE_H

#include <stddef.h>

#include <eas/device.h>
#include <eas/stream.h>

#ifdef __cplusplus
extern "C" {
#endif

int console_init(const struct device *uart_dev);

ssize_t console_read(void *buf, size_t size);

/** @brief Non-blocking read: take whatever is buffered right now.
 *         @return bytes taken (0 = nothing available). */
ssize_t console_poll(void *buf, size_t size);

ssize_t console_write(void *buf, size_t size);

/** Line-level output serialization.  printk() writes through the
 *  polled UART path, console_write() through the TX ring; without
 *  a shared lock the two interleave mid-line on the wire.  Whole
 *  logical lines (a printk call, a log line) hold this mutex so
 *  concurrent writers stay line-atomic.  ISR context must NOT
 *  take it (a mutex from an ISR is illegal -- fault output
 *  interleaves and that is accepted). */
void console_line_lock(void);
void console_line_unlock(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_CONSOLE_H */
