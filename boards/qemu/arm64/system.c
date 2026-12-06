/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QEMU virt aarch64 board initialization
 *
 * Board hook called by eas_boot() (kernel/init.c) after BSS is
 * cleared and the boot stack is set up.  All this board has to do
 * by hand is turn the MMU on: RAM becomes Normal, cacheable memory
 * (arch/arm64/mmu.c), which must precede the first memset() -- the
 * C library writes 16 bytes at a time, which Device memory only
 * allows 16-byte aligned.  Everything else is DT-driven and the
 * same on every board: the generated EARLY-level entries bring up
 * the GIC and the PL011 (dt_init_early, prio 0), then select the
 * console and print the boot banner (prio 1).  The kernel heap and
 * kernel objects are initialized by eas_boot() after those entries;
 * interrupts stay disabled until the first eret into the initial
 * thread (SPSR I bit clear in the thread's initial frame).
 */

#include <eas/config.h>
#include "board.h"

#include <eas/arch.h>
#include <mmu.h>

extern char __isr_stack_bottom__[];
extern char __isr_stack_top__[];

void eas_board_init(void)
{
	arm64_mmu_init();
}
