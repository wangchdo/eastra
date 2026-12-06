/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel init internal interface (kernel-private)
 *
 * Deprecated forwarding shim: it only includes the public header
 * <eas/kernel.h>, which declares eas_kernel_start().  eas_kernel_init()
 * stayed kernel-private and is declared in init.h.
 * Existing kernel-private callers may still include this file; new
 * code (boards, tests, applications) should include <eas/kernel.h>
 * directly.  Scheduler internals (ready queue, pick_next) live in
 * sched.h; the architecture porting interface lives in <eas/arch.h>.
 */

#ifndef EAS_KERNEL_THREAD_H
#define EAS_KERNEL_THREAD_H

#include <eas/kernel.h>

#endif /* EAS_KERNEL_THREAD_H */
