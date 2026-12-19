/* SPDX-License-Identifier: Apache-2.0 */
#include <eas/arch.h>
#include "arch_irq.h"
#include "tc3xx_soc.h"
#include "tricore.h"

#define STM_CMP0    (TC3XX_STM0_BASE + 0x30u)
#define STM_CMCON   (TC3XX_STM0_BASE + 0x38u)
#define STM_ICR     (TC3XX_STM0_BASE + 0x3cu)
#define STM_ISCR    (TC3XX_STM0_BASE + 0x40u)
#define TICK_CYCLES (CONFIG_TC3XX_STM_HZ / CONFIG_TICKS_PER_SEC)

_Static_assert(CONFIG_TC3XX_STM_HZ % CONFIG_TICKS_PER_SEC == 0,
	       "STM frequency must be an integer multiple of tick frequency");
static uint32_t deadline;

void arch_timer_init(void)
{
	tc_write32(STM_CMCON, 31); /* low 32 bits, compare 0 */
	tc_write32(STM_ISCR, 1);
	deadline = tc_read32(TC3XX_STM0_TIM0) + TICK_CYCLES;
	tc_write32(STM_CMP0, deadline);
	if (arch_irq_connect(EAS_CLOCK_IRQ, 2) != 0)
		tc_fatal(0xfd, EAS_CLOCK_IRQ);
	tc_write32(STM_ICR, 1);
}

void arch_timer_rearm(void)
{
	tc_write32(STM_ISCR, 1);
	deadline += TICK_CYCLES;
	tc_write32(STM_CMP0, deadline);
	/* Delayed service must catch up, not wait for the 32-bit counter to wrap.
	 * Re-pend through SRC (SETR bit 26); each ISR accounts for one tick. */
	if ((int32_t)(tc_read32(TC3XX_STM0_TIM0) - deadline) >= 0) {
		uintptr_t src = 0xf0038000u + EAS_CLOCK_IRQ * 4;

		tc_write32(src, tc_read32(src) | (1u << 26));
	}
}
