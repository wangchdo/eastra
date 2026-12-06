/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARMv7-M system tick (kernel clock)
 *
 * The 24-bit down-counting SysTick runs periodic with
 * CLKSOURCE = processor clock (HCLK), so the reload value is
 * CONFIG_ARM_SYSTICK_HZ / CONFIG_TICKS_PER_SEC.  On a chip whose
 * reset clock tree feeds HCLK from a default source (the STM32L4
 * reset state is MSI 4 MHz, which QEMU models), no PLL bring-up is
 * needed for a working tick.
 */

#include <stdint.h>

#include <eas/config.h>
#include <eas/arch.h>

#include "cortexm.h"

void arch_timer_init(void)
{
	uint32_t reload = CONFIG_ARM_SYSTICK_HZ / CONFIG_TICKS_PER_SEC;

	if (reload < 2)
		reload = 2;
	if (reload > 0x1000000u) /* 24-bit counter */
		reload = 0x1000000u;

	/* System exception priorities (RM0090 B3.4): the reset default
	 * is 0 -- the HIGHEST level -- for everything, which lets
	 * PendSV preempt/coalesce arbitrarily against the other
	 * system handlers during tail-chaining.  Give SysTick the
	 * same tier as the peripheral IRQs and drop PendSV to the
	 * lowest implemented level: the deferred context switch must
	 * only run once every other exception has fully unwound (the
	 * standard Cortex-M scheduling design).  Both bytes go through
	 * CORTEXM_PRIO_BYTE so the tiers land in the implemented
	 * priority bits (4 on STM32, 3 on the nRF5340). */
	sys_write32(CORTEXM_SCB_SHPR3,
		    (0xFFu << 16) |                        /* PendSV  (exception 14) */
			    (CORTEXM_PRIO_BYTE(1) << 24)); /* SysTick (exception 15) */

	sys_write32(CORTEXM_SYST_RVR, reload - 1u);
	sys_write32(CORTEXM_SYST_CVR, 0);
	sys_write32(CORTEXM_SYST_CSR, CORTEXM_SYST_CSR_ENABLE | CORTEXM_SYST_CSR_TICKINT |
					      CORTEXM_SYST_CSR_CLKSOURCE);
}

void arch_timer_rearm(void)
{
	/* Periodic mode re-arms itself; read CSR to swallow any
	 * latched COUNTFLAG. */
	(void)sys_read32(CORTEXM_SYST_CSR);
}
