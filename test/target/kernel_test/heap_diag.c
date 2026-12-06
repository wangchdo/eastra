/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "heap" shell command -- default-heap stats + integrity check
 *
 * Diagnostic helper for chasing memory-corruption issues: prints the
 * running allocation statistics and walks the chunk chain (with
 * CONFIG_HEAP_VALIDATE compiled in) to report corruption.  Run it
 * periodically during a soak; a flip from OK to CORRUPT marks the
 * moment something smashed the heap.
 */

#include <eas/mm.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

static void heap_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	struct eas_heap_info info;

	if (eas_malloc_info(&info) == 0)
		printk("heap: total=%u used=%u max_used=%u allocs=%u free_chunks=%u\n",
		       (unsigned)info.total, (unsigned)info.used, (unsigned)info.max_used,
		       (unsigned)info.nalloc, (unsigned)info.nfree);
	else
		printk("heap: no default heap\n");

	printk("heap: validate %s\n", eas_malloc_validate() ? "OK" : "CORRUPT");
}

EAS_SHELL_CMD_ADD(heap, heap_cmd, "heap stats + integrity check");
