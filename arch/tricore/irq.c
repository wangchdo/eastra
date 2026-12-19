/* SPDX-License-Identifier: Apache-2.0 */
#include <errno.h>
#include <eas/arch.h>
#include <eas/irq.h>
#include "tricore.h"

#define SRC_BASE        0xf0038000u
#define SRC_SRE         (1u << 10)
#define SRC_CLRR        (1u << 25)
#define SRC_CONFIG_MASK (0xffu | SRC_SRE | (7u << 11))

static uint16_t priority_source[256]; /* source + 1, zero means unassigned */
static unsigned int irq_depth;

unsigned int arch_irq_lock(void)
{
	unsigned int key;

	__asm__ volatile("disable %0" : "=d"(key) : : "memory");
	return key;
}

void arch_irq_restore(unsigned int key)
{
	__asm__ volatile("restore %0" : : "d"(key) : "memory");
}

bool arch_irq_enabled(void)
{
	return (tc_icr() & TC_ICR_IE) != 0;
}

unsigned int arch_kernel_irq_lock(void)
{
	return arch_irq_lock();
}

void arch_kernel_irq_restore(unsigned int key)
{
	arch_irq_restore(key);
}

bool arch_kernel_irq_enabled(void)
{
	return arch_irq_enabled();
}

bool arch_in_isr(void)
{
	return irq_depth != 0;
}

void tc_irq_init(void)
{
	for (unsigned int i = 0; i < 256; i++)
		priority_source[i] = 0;
}

int arch_irq_hw_to_irq(unsigned int hw_irq)
{
	return hw_irq < CONFIG_NR_IRQS ? (int)hw_irq : -1;
}

int arch_irq_connect(unsigned int hw_irq, unsigned int prio)
{
	if (arch_irq_hw_to_irq(hw_irq) < 0 || prio > 255)
		return -EINVAL;
	if (prio == 0)
		prio = 1;
	unsigned int key = arch_irq_lock();
	int result = 0;

	if (priority_source[prio] != 0 && priority_source[prio] != hw_irq + 1) {
		result = -EBUSY;
		goto out;
	}
	/* One SRC per priority: the CPU's CCPN identifies it without a scan. */
	for (unsigned int i = 1; i < 256; i++) {
		if (priority_source[i] == hw_irq + 1)
			priority_source[i] = 0;
	}
	priority_source[prio] = (uint16_t)(hw_irq + 1);
	uint32_t reg = tc_read32(SRC_BASE + hw_irq * 4);

	reg &= ~SRC_CONFIG_MASK;
	tc_write32(SRC_BASE + hw_irq * 4, reg | prio | SRC_SRE | SRC_CLRR);
out:
	arch_irq_restore(key);
	return result;
}

int arch_irq_disconnect(unsigned int hw_irq)
{
	if (arch_irq_hw_to_irq(hw_irq) < 0)
		return -EINVAL;
	unsigned int key = arch_irq_lock();

	tc_write32(SRC_BASE + hw_irq * 4, (tc_read32(SRC_BASE + hw_irq * 4) & ~SRC_SRE) | SRC_CLRR);
	for (unsigned int i = 1; i < 256; i++) {
		if (priority_source[i] == hw_irq + 1)
			priority_source[i] = 0;
	}
	arch_irq_restore(key);
	return 0;
}

uint32_t tc_irq_handler(uint32_t lower)
{
	uint32_t prio = tc_icr() & 0xffu;
	unsigned int source = priority_source[prio];

	if (source == 0)
		tc_fatal(0xfe, prio);
	irq_depth++;
	eas_irq_dispatch((int)source - 1);
	irq_depth--;
	/* IE stays clear throughout the handler: switches occur only at this tail. */
	return tc_context_switch(lower);
}
