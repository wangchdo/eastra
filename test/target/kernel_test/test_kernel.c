/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "test_kernel" shell command -- run every target-side kernel test
 *
 * Single shell entry point that runs all kernel test suites (thread,
 * sem, mm, sched, mutex, event, msgq, work, fp) in turn.  Each suite owns
 * a file-scope failure counter (reset on entry, returned as its count);
 * this file accumulates the grand total.
 *
 * Net stack tests live in separate shell commands:
 *   test_net  -- unit tests (nbuf, routing, byte order, TCP handshake)
 *   test_udp  -- on-wire UDP echo round-trip
 *   test_tcp  -- on-wire TCP client/server handshake
 */

#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include "test_kernel.h"

static void test_kernel_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	int total = 0;

#ifdef CONFIG_ARCH_TRICORE
	/* Allow idle to reap threads that exited before this run. */
	eas_thread_sleep(20);
	unsigned int before = test_tricore_free_csa();
#endif

	printk("\n[test_kernel] running all kernel tests...\n");

	total += test_thread_run();
	total += test_sem_run();
	total += test_mm_run();
	total += test_sched_run();
	total += test_mutex_run();
	total += test_event_run();
	total += test_msgq_run();
	total += test_work_run();
	total += test_fp_run();

#ifdef CONFIG_ARCH_TRICORE
	eas_thread_sleep(20);
	unsigned int after = test_tricore_free_csa();

	printk("[test_kernel] CSA free before=%u after=%u %s\n", before, after,
	       before == after ? "PASS" : "FAIL");
	if (after != before)
		total++;
#endif

	if (total == 0)
		printk("\n[test_kernel] ALL PASSED\n");
	else
		printk("\n[test_kernel] %d FAILURE(S)\n", total);
}

EAS_SHELL_CMD_ADD(test_kernel, test_kernel_cmd, "run all kernel tests on target");
