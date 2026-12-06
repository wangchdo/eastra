/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QEMU virt board configuration (RV32)
 *
 * Aggregates the board's memory map, IRQ numbers, and stack sizes so
 * boot / system code has a single include point.
 */

#ifndef EAS_BOARD_QEMU_RISCV32_BOARD_H
#define EAS_BOARD_QEMU_RISCV32_BOARD_H

#include <eas/config.h>
#include "clint.h"
#include "plic.h"

/* Single hart for this port. */
#define QEMU_RISCV_NHARTS 1

/** System (boot / ISR) stack size in bytes. */
#define QEMU_RISCV_SYS_STACK_SIZE CONFIG_ISR_STACK_SIZE

/** Heap region: starts at the end of the kernel image (provided by the
 * linker script as __heap_start__) and runs to the top of RAM. */
extern char __heap_start__[];
extern char __heap_end__[];

#endif /* EAS_BOARD_QEMU_RISCV32_BOARD_H */
