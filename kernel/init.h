/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Kernel init internal interface (kernel-private)
 *
 * Declares eas_kernel_init(), the kernel-object bring-up called by
 * eas_boot() (target builds) and directly by the host-side unit
 * tests.  This is not a public API: boards and applications never
 * call it.  The public boot/start interface lives in <eas/kernel.h>.
 */

#ifndef EAS_KERNEL_INIT_H
#define EAS_KERNEL_INIT_H

/**
 * @brief Initialize kernel data structures.
 *
 * Calls per-subsystem init (e.g. ksched_init) and prepares the
 * scheduler for thread creation.  Called from eas_boot() before any
 * thread is created.
 */
void eas_kernel_init(void);

#endif /* EAS_KERNEL_INIT_H */
