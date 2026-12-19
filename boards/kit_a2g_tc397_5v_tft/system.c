/* SPDX-License-Identifier: Apache-2.0 */
#include <eas/arch.h>
#include <eas/drivers/uart.h>
#include <generated/dt_devices.h>
#include "tricore.h"
#include "tc3xx_soc.h"
#include "tc3xx_tlf35584.h"

void eas_board_init(void)
{
	tc3xx_soc_init();
#ifdef DT_ALIAS_PMIC
	bool wwd_off = tlf35584_disable_window_watchdog(DT_ALIAS_PMIC);
#endif
	tc_irq_init();
	DT_ALIAS_SERIAL0_INIT();
	uart_console_set(DT_CONSOLE);
#ifdef DT_ALIAS_PMIC
	if (!wwd_off) {
		for (const char *p = "[TLF35584] WWD disable failed\r\n"; *p; p++)
			arch_putc(*p);
	}
#endif
}
