/* SPDX-License-Identifier: Apache-2.0 */
#include <stdint.h>
#include <eas/arch.h>
#include "tricore.h"
#include "tc3xx_soc.h"

extern uint32_t _sdata[], _edata[], _sidata[];
extern uint32_t __bss_start__[], __bss_end__[];
extern void eas_boot(void);

void tc_boot(void)
{
	/* CSA and the stack are ready. The reset watchdog interval can expire
	 * while clearing BSS, so handle both on-chip watchdogs first.
	 */
	tc3xx_disable_watchdogs();
	uint32_t *src = _sidata;

	for (uint32_t *dst = _sdata; dst < _edata; dst++)
		*dst = *src++;
	for (uint32_t *dst = __bss_start__; dst < __bss_end__; dst++)
		*dst = 0;

	eas_boot();
	tc_fatal(0xff, 0);
}

/* Debugger-visible even when a trap happens before the UART is ready. */
volatile uint32_t tc_last_trap_class;
volatile uint32_t tc_last_trap_tin;

void tc_fatal(uint32_t trap_class, uint32_t tin)
{
	__asm__ volatile("disable" : : : "memory");
	tc_last_trap_class = trap_class;
	tc_last_trap_tin = tin;
	for (;;)
		__asm__ volatile("debug");
}

void arch_cpu_idle(void)
{
	__asm__ volatile("wait" : : : "memory");
}
