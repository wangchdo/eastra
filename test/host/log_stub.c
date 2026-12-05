/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Host build stand-in for the log subsystem's eas_log_emit()
 *
 * The real one (subsys/log/log.c) formats into a ring buffer that a
 * kernel thread drains onto the console, and brings the semaphores,
 * the console and a shell command with it: more kernel than a unit
 * test of the heap or a list wants to link.  A source under test that
 * logs -- lib/heap/heap.c, with one warning about a freed foreign
 * pointer -- calls this instead, and the line goes straight to
 * stdout.  Linked wherever the heap is (EAS_HOST_HEAP_SOURCES in
 * CMakeLists.txt).
 */

#include <stdarg.h>
#include <stdio.h>

#include <eas/log.h>

void eas_log_emit(struct eas_log_module *mod, unsigned int level, const char *fmt, ...)
{
	va_list args;

	printf("[log %s:%u] ", mod->name, level);
	va_start(args, fmt);
	vprintf(fmt, args);
	va_end(args);
	putchar('\n');
}
