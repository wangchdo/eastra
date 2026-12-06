/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QEMU virt aarch64 board initialization
 *
 * Board hook called by eas_boot() (kernel/init.c) after BSS is
 * cleared and the boot stack is set up.  Turns the MMU on -- until
 * then RAM is Device memory, which the C library's unaligned 16-byte
 * memset() stores fault on -- then initializes the console UART
 * (PL011, poll + interrupt driven) and the GIC.  The kernel heap and
 * kernel objects are initialized by eas_boot() after this hook
 * returns.  Interrupts are left disabled here; the first eret into
 * the initial thread enables them (SPSR I bit clear in the thread's
 * initial frame).
 */

#include <eas/config.h>
#include "board.h"

#include <generated/dt_devices.h>
#include <eas/console.h>
#include <eas/drivers/uart.h>
#include <eas/arch.h>
#include <eas/sys/printk.h>
#include <gic.h>
#include <mmu.h>

extern char __isr_stack_bottom__[];
extern char __isr_stack_top__[];

void eas_board_init(void)
{
	/* MMU and caches first: without them RAM is Device memory,
	 * which has to be accessed naturally aligned, and the C
	 * library's memset() stores 16 bytes at a time to whatever
	 * address it is given -- a fault on QEMU 11 as on hardware. */
	arm64_mmu_init();

	/* Then the GIC: the device init hook below connects the PL011
	 * interrupt line, and the timer PPI armed later by eas_boot()
	 * must be routable.  (The ISR stack is poisoned from head.S
	 * before any frame exists on it.) */
	gic_init();

	/* Console UART: the DT-generated PL011 instance's uniform init
	 * hook programs the UART and registers its ISR; then select it
	 * as the early polling console for printk/trap output. */
	DT_ALIAS_SERIAL0_INIT();
	uart_console_set(DT_CONSOLE);
	printk("\n[eastra] qemu_arm64 boot\n");

	/* Interrupt-driven console stream on top of the UART. */
}
