/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Memory-mapped I/O accessors
 *
 * Byte/half/word/doubleword MMIO reads and writes with a compiler
 * barrier so accesses are not reordered around the device register
 * touch.  Volatile-qualified pointer casts keep the access width.
 */

#ifndef RISCV_SYS_IO_H
#define RISCV_SYS_IO_H

#include <stdint.h>

static inline uint8_t sys_read8(uintptr_t addr)
{
	uint8_t v = *(volatile uint8_t *)addr;
	__asm__ volatile("" ::: "memory");
	return v;
}

static inline void sys_write8(uintptr_t addr, uint8_t v)
{
	__asm__ volatile("" ::: "memory");
	*(volatile uint8_t *)addr = v;
}

static inline uint16_t sys_read16(uintptr_t addr)
{
	uint16_t v = *(volatile uint16_t *)addr;
	__asm__ volatile("" ::: "memory");
	return v;
}

static inline void sys_write16(uintptr_t addr, uint16_t v)
{
	__asm__ volatile("" ::: "memory");
	*(volatile uint16_t *)addr = v;
}

static inline uint32_t sys_read32(uintptr_t addr)
{
	uint32_t v = *(volatile uint32_t *)addr;
	__asm__ volatile("" ::: "memory");
	return v;
}

static inline void sys_write32(uintptr_t addr, uint32_t v)
{
	__asm__ volatile("" ::: "memory");
	*(volatile uint32_t *)addr = v;
}

static inline uint64_t sys_read64(uintptr_t addr)
{
	uint64_t v = *(volatile uint64_t *)addr;
	__asm__ volatile("" ::: "memory");
	return v;
}

static inline void sys_write64(uintptr_t addr, uint64_t v)
{
	__asm__ volatile("" ::: "memory");
	*(volatile uint64_t *)addr = v;
}

#endif /* RISCV_SYS_IO_H */
