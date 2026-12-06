/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef ARM64_SYS_IO_H
#define ARM64_SYS_IO_H

#include <stdint.h>

static inline uint8_t sys_read8(uintptr_t addr)
{
	uint8_t v;
	__asm__ volatile("ldrb %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	return v;
}

static inline void sys_write8(uintptr_t addr, uint8_t v)
{
	__asm__ volatile("strb %w0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

static inline uint16_t sys_read16(uintptr_t addr)
{
	uint16_t v;
	__asm__ volatile("ldrh %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	return v;
}

static inline void sys_write16(uintptr_t addr, uint16_t v)
{
	__asm__ volatile("strh %w0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

static inline uint32_t sys_read32(uintptr_t addr)
{
	uint32_t v;
	__asm__ volatile("ldr %w0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	return v;
}

static inline void sys_write32(uintptr_t addr, uint32_t v)
{
	__asm__ volatile("str %w0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

static inline void sys_set_bits(uintptr_t addr, uint32_t mask)
{
	sys_write32(addr, sys_read32(addr) | mask);
}

static inline void sys_clear_bits(uintptr_t addr, uint32_t mask)
{
	sys_write32(addr, sys_read32(addr) & ~mask);
}

#endif /* ARM64_SYS_IO_H */
