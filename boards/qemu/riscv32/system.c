/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QEMU virt board initialization (RV32)
 *
 * Board hook called by eas_boot() (kernel/init.c) after BSS is
 * cleared and the boot stack is set up.  Initializes the console,
 * PLIC, and the interrupt-driven console stream.  The kernel heap and
 * kernel objects are initialized by eas_boot() after this hook
 * returns.  Interrupts are left disabled here; the first mret into
 * the initial thread sets mstatus.MIE (via MPIE in the thread's
 * initial frame) so the tick starts flowing once the scheduler runs.
 */

#include <eas/config.h>
#include "board.h"
#include "plic.h"

#include <eas/console.h>
#include <eas/drivers/uart.h>
#include <eas/arch.h>

#include <generated/dt_devices.h>

void eas_board_init(void)
{
	/* Initialize the PLIC first so device init hooks can register
	 * their ISRs. */
	plic_init();

	/* Bring up the console UART (instance from board.dts; the
	 * generated macros are named by node label/alias, not driver, so
	 * swapping the chip keeps this code valid). */
	DT_ALIAS_SERIAL0_INIT();

	uart_console_set(DT_CONSOLE);
	arch_putc('\n');
	for (const char *p = "[eastra] qemu_riscv32 boot\n"; *p; p++)
		arch_putc(*p);
}
