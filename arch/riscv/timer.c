/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V machine timer startup
 *
 * Programs the first mtimecmp deadline and enables the machine timer
 * interrupt (mie.MTIE).  Called from kclock_init() so the kernel's
 * tick handler is registered before the timer starts firing.  The
 * per-tick rearm lives in clint.c (arch_timer_rearm()); this routine
 * only handles the one-time bring-up.
 */

#include <eas/config.h>
#include "clint.h"
#include "riscv_csr.h"
#include "riscv_encoding.h"

void arch_timer_init(void)
{
	clint_timer_schedule(CLINT_TICK_INTERVAL);
	clint_timer_enable();
}
