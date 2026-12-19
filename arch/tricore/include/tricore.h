/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EAS_TRICORE_H
#define EAS_TRICORE_H

#include <stdbool.h>
#include <stdint.h>

#define TC_PCXI_MASK 0x000fffffu
#define TC_PCXI_UL   (1u << 20)
#define TC_PCXI_PIE  (1u << 21)
#define TC_ICR_IE    (1u << 15)

/* Always inline: CALL itself consumes a CSA; FCX changes must not be
 * hidden behind an out-of-line accessor. */
#define TC_INLINE static inline __attribute__((always_inline))
#define TC_READ(name, reg)                                                     \
	TC_INLINE uint32_t name(void)                                          \
	{                                                                      \
		uint32_t value;                                                \
		__asm__ volatile("mfcr %0, " #reg : "=d"(value) : : "memory"); \
		return value;                                                  \
	}
#define TC_WRITE(name, reg)                                                                        \
	TC_INLINE void name(uint32_t value)                                                        \
	{                                                                                          \
		__asm__ volatile("dsync\n\tmtcr " #reg ", %0\n\tisync" : : "d"(value) : "memory"); \
	}

TC_READ(tc_icr, 0xfe2c)
TC_READ(tc_fcx, 0xfe38)
TC_READ(tc_lcx, 0xfe3c)
TC_WRITE(tc_set_fcx, 0xfe38)

TC_INLINE void tc_dsync(void)
{
	__asm__ volatile("dsync" : : : "memory");
}

TC_INLINE uint32_t *tc_csa_addr(uint32_t link)
{
	return (uint32_t *)(((link & 0xf0000u) << 12) | ((link & 0xffffu) << 6));
}

TC_INLINE uint32_t tc_csa_link(const void *addr)
{
	uintptr_t raw = (uintptr_t)addr;
	return ((raw & 0xf0000000u) >> 12) | ((raw & 0x003fffc0u) >> 6);
}

TC_INLINE uint32_t tc_read32(uintptr_t address)
{
	return *(volatile uint32_t *)address;
}

TC_INLINE void tc_write32(uintptr_t address, uint32_t value)
{
	*(volatile uint32_t *)address = value;
}

uint32_t tc_context_switch(uint32_t saved);
uint32_t tc_irq_handler(uint32_t lower);
uint32_t tc_syscall_handler(uint32_t lower);
bool tc_context_valid(uint32_t lower);
void tc_csa_release(uint32_t link);
void tc_irq_init(void);
void tc_fatal(uint32_t trap_class, uint32_t tin) __attribute__((noreturn));

#endif
