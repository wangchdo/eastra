/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EAS_TC3XX_TLF35584_H
#define EAS_TC3XX_TLF35584_H

#include <stdbool.h>
#include <stdint.h>

struct tc3xx_qspi_pin {
	uint8_t port, pin;
	uint8_t select; /* Output alternate or MRST input selection */
	uint8_t pad;
};

struct tc3xx_tlf35584_config {
	uintptr_t base;
	uint8_t chip_select;
	struct tc3xx_qspi_pin sclk, mosi, miso, cs;
};

bool tlf35584_disable_window_watchdog(const struct tc3xx_tlf35584_config *cfg);

#endif
