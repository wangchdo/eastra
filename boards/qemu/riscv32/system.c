/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QEMU virt board initialization (RV32)
 *
 * Board hook called by eas_boot() (kernel/init.c) after BSS is
 * cleared and the boot stack is set up.  The stock -machine virt
 * needs nothing from the board before the DT bring-up: the PLIC
 * and the console UART are DT instances, and the generated
 * EARLY-level entries bring them up (dt_init_early at prio 0, then
 * the console and the boot banner at prio 1) as on every board.
 * The kernel heap and kernel objects are initialized by eas_boot()
 * after those entries.  Interrupts are left disabled here; the
 * first mret into the initial thread sets mstatus.MIE (via MPIE in
 * the thread's initial frame) so the tick starts flowing once the
 * scheduler runs.
 */

#include <eas/config.h>
#include "board.h"

void eas_board_init(void)
{
	/* Nothing to bring up by hand: see the file comment. */
}
