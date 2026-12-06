/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DAC output sample
 *
 * Registers the 'dac' shell command on the board's wired DAC
 * channel (DAC1_OUT1, PA4 on the Explorer -- the official demo's
 * DAC_OUT1):
 *
 *   dac                    staircase sweep 0..3300 mV in 300 mV
 *                          steps, 20 ms per step, then settle at 0
 *   dac <mv>               park the output at <mv> millivolts
 *   dac watch <mv> [ms]    park the output at <mv> and print the
 *                          ADC's live reading of it (PA4 shorted
 *                          to PA5 with a jumper, the official
 *                          demo's loopback) every <ms> until any
 *                          key arrives
 *
 * 'dac <mv>' is the interactive sibling of the official demo's
 * USMART dac_set_voltage() call; 'dac watch' is its LCD -- DAC VOL
 * and ADC VOL side by side, updating until stopped.
 */

#include <string.h>

#include <eas/console.h>
#include <eas/drivers/adc.h>
#include <eas/drivers/dac.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <generated/dt_devices.h>

/* The Explorer wired channel: DAC1 output 1 on PA4. */
#define OUT_CHANNEL 1u
#define VREF_MV     3300u
#define STEP_MV     300u
#define STEP_MS     20u

/* The loopback input: ADC1_IN5 on PA5 (jumpered from PA4). */
#define LOOPBACK_CHANNEL  5u
#define WATCH_INTERVAL_MS 200u

/* The kernel libc has no stdlib: parse decimal by hand. */
static unsigned parse_dec(const char *s)
{
	unsigned v = 0u;

	for (; *s >= '0' && *s <= '9'; s++)
		v = v * 10u + (unsigned)(*s - '0');
	return v;
}

/** One-time channel bring-up: 12 bits right-aligned (the BSP
 *  demo's DAC_ALIGN_12B_R); writes are rejected before this. */
static int dac_ready(void)
{
	int rc = dac_setup(DT_DAC1, OUT_CHANNEL, 12u);

	if (rc != 0)
		printk("dac: setup failed (%d)\n", rc);
	return rc;
}

static int dac_park(unsigned mv)
{
	int rc = dac_write_mv(DT_DAC1, OUT_CHANNEL, mv);

	if (rc != 0)
		printk("dac: write failed (%d)\n", rc);
	return rc;
}

static void dac_watch(unsigned mv, unsigned interval_ms)
{
	if (dac_park(mv) != 0)
		return;

	printk("dac: ch%u -> %u mV, watching the adc (any key stops)\n", OUT_CHANNEL, mv);

	for (;;) {
		int read = adc_read_mv(DT_ADC1, LOOPBACK_CHANNEL);

		if (read < 0) {
			printk("dac: adc read failed (%d)\n", read);
			return;
		}
		printk("dac: %u mV | adc: %d mV\n", mv, read);

		eas_thread_sleep(interval_ms);

		uint8_t key;

		if (console_poll(&key, sizeof(key)) > 0)
			return;
	}
}

static void dac_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (dac_ready() != 0)
		return;

	if (argc >= 3u && strcmp(argv[1], "watch") == 0) {
		unsigned interval = WATCH_INTERVAL_MS;

		if (argc >= 4u) {
			/* A bad argument keeps the 200 ms default. */
			unsigned v = parse_dec(argv[3]);

			if (v > 0u)
				interval = v;
		}
		dac_watch(parse_dec(argv[2]), interval);
		return;
	}

	if (argc >= 2u) {
		/* dac <mv>: park the output (USMART-style). */
		unsigned v = parse_dec(argv[1]);

		if (dac_park(v) == 0)
			printk("dac: ch%u -> %u mV\n", OUT_CHANNEL, v);
		return;
	}

	/* dac: staircase sweep, the BSP demo's wave shape. */
	printk("dac: sweeping ch%u 0..%u mV, %u mV steps\n", OUT_CHANNEL, VREF_MV, STEP_MV);

	for (unsigned mv = 0; mv <= VREF_MV; mv += STEP_MV) {
		if (dac_park(mv) != 0)
			return;
		eas_thread_sleep(STEP_MS);
	}

	eas_thread_sleep(STEP_MS);
	dac_park(0u);
	printk("dac: sweep done, output back to 0\n");
}

EAS_SHELL_CMD_ADD(dac, dac_cmd,
		  "dac [mv|watch <mv> [ms]]: sweep, park, or park + live ADC readback");
