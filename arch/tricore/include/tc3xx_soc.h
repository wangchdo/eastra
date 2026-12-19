/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EAS_TC3XX_SOC_H
#define EAS_TC3XX_SOC_H
#include <stdint.h>

#define TC3XX_STM0_BASE 0xf0001000u
#define TC3XX_STM0_TIM0 (TC3XX_STM0_BASE + 0x10u)

void tc3xx_soc_init(void);
void tc3xx_disable_watchdogs(void);
uint32_t tricore_cpu_endinit_clear(void);
void tricore_cpu_endinit_set(uint32_t password);
#endif
