/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Target-side kernel test suites (single "test_kernel" command)
 *
 * Every test_*.c file in this directory contributes a test suite
 * (a function named test_<suite>_run) that the single "test_kernel"
 * shell command calls in turn.  Each suite owns a file-scope failure
 * counter (declared via EAS_TEST_DEFINE_COUNTER() in test_assert.h),
 * resets it on entry, and returns its count so test_kernel can
 * accumulate a grand total.
 */

#ifndef TEST_TARGET_KERNEL_TEST_KERNEL_H
#define TEST_TARGET_KERNEL_TEST_KERNEL_H

/*
 * Pull in the non-fatal assertion macros (TEST_CHECK / TEST_ASSERT_*)
 * and the counter helpers (EAS_TEST_DEFINE_COUNTER / EAS_TEST_RESET /
 * EAS_TEST_FAILURES).  Each test_*.c file defines its own counter;
 * each run function resets it on entry and returns it.
 */
#include "test_assert.h"

#include <eas/config.h>

/* Stack for a test worker with a short call chain.  A thread must keep
 * room for one exception frame below its own frames, and on arm64
 * that frame carries the FP/SIMD registers too (ARM64_FP_SUPPORT):
 * 800 bytes, against a few dozen on the Cortex-M and RISC-V ports. */
#ifdef CONFIG_ARCH_ARM64
#define TEST_STACK_SMALL 2048
#else
#define TEST_STACK_SMALL 1024
#endif

/* One per test_*.c file.  Prints its own "[test_<suite>] running..."
 * header and per-check lines; resets its counter on entry and returns
 * the number of failures seen in this suite. */
int test_thread_run(void);
int test_sem_run(void);
int test_mm_run(void);
int test_sched_run(void);
int test_mutex_run(void);
int test_event_run(void);
int test_msgq_run(void);
int test_work_run(void);
int test_fp_run(void);

#ifdef CONFIG_ARCH_TRICORE
unsigned int test_tricore_free_csa(void);
#endif

#endif /* TEST_TARGET_KERNEL_TEST_KERNEL_H */
