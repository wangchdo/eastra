/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief MMIO register access helpers (ARMv7-M)
 *
 * Inline-asm load/stores, matching the other arch ports: the asm
 * barrier keeps the optimizer from "proving" dereferences invalid
 * (-Warray-bounds false positives on volatile pointer arithmetic).
 * Argument order is (address, value), as everywhere else.
 */

#ifndef EAS_ARCH_ARM_SYS_IO_H
#define EAS_ARCH_ARM_SYS_IO_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

static inline void sys_write8(uintptr_t addr, uint8_t v)
{
	__asm volatile("strb %0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

static inline void sys_write16(uintptr_t addr, uint16_t v)
{
	__asm volatile("strh %0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

static inline void sys_write32(uintptr_t addr, uint32_t v)
{
	__asm volatile("str %0, [%1]" : : "r"(v), "r"(addr) : "memory");
}

static inline uint8_t sys_read8(uintptr_t addr)
{
	uint8_t v;

	__asm volatile("ldrb %0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	return v;
}

static inline uint16_t sys_read16(uintptr_t addr)
{
	uint16_t v;

	__asm volatile("ldrh %0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	return v;
}

static inline uint32_t sys_read32(uintptr_t addr)
{
	uint32_t v;

	__asm volatile("ldr %0, [%1]" : "=r"(v) : "r"(addr) : "memory");
	return v;
}

/** Set the bits in @p mask at the MMIO word. */
static inline void sys_set_bits(uintptr_t addr, uint32_t mask)
{
	sys_write32(addr, sys_read32(addr) | mask);
}

/** Clear the bits in @p mask at the MMIO word. */
static inline void sys_clear_bits(uintptr_t addr, uint32_t mask)
{
	sys_write32(addr, sys_read32(addr) & ~mask);
}

#ifdef __cplusplus
}
#endif

#endif /* EAS_ARCH_ARM_SYS_IO_H */
