/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */
#ifndef EAS_KERNEL_WORK_H
#define EAS_KERNEL_WORK_H

/**
 * @brief Initialize the kernel workqueue (kernel-private).
 *
 * Sets up the pending list, the wake-up semaphore and the
 * workqueue thread.  Called from eas_kernel_init() after
 * ksched_init() (thread creation needs the scheduler up) and
 * before kclock_init() (the first tick must find everything
 * ready).
 */
void kwork_init(void);

#endif /* EAS_KERNEL_WORK_H */
