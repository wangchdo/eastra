/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ADC potentiometer sample
 *
 * Registers the 'adc' shell command on the board potentiometer
 * (ADC1_IN5, PA5 on the Explorer -- the official demo's
 * ADC_ADCX_CHY):
 *
 *   adc              average 10 conversions, print raw + millivolts
 *   adc <times>      average <times> conversions
 *   adc watch [ms]   live mode: one millivolt reading every <ms>
 *                    (default 200) until any key arrives -- turn
 *                    the potentiometer to watch the number move
 */

#include <string.h>

#include <eas/console.h>
#include <eas/drivers/adc.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <generated/dt_devices.h>

/* The Explorer potentiometer: ADC1 channel 5 on PA5. */
#define POT_CHANNEL       5u
#define WATCH_INTERVAL_MS 200u

static void adc_watch(unsigned interval_ms)
{
	printk("adc: watching ch%u, any key stops\n", POT_CHANNEL);

	for (;;) {
		int mv = adc_read_mv(DT_ADC1, POT_CHANNEL);

		if (mv < 0) {
			printk("adc: read failed (%d)\n", mv);
			return;
		}
		printk("adc: %d mV\n", mv);

		eas_thread_sleep(interval_ms);

		uint8_t key;

		if (console_poll(&key, sizeof(key)) > 0)
			return;
	}
}

static void adc_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc >= 2u && strcmp(argv[1], "watch") == 0) {
		unsigned interval = WATCH_INTERVAL_MS;

		if (argc >= 3u) {
			/* Cheap decimal parse; a bad argument keeps 200. */
			unsigned v = 0u;

			for (const char *s = argv[2]; *s >= '0' && *s <= '9'; s++)
				v = v * 10u + (unsigned)(*s - '0');
			if (v > 0u)
				interval = v;
		}
		adc_watch(interval);
		return;
	}

	unsigned times = 10u;

	if (argc >= 2u) {
		/* Cheap decimal parse; a bad argument just keeps 10. */
		unsigned v = 0u;

		for (const char *s = argv[1]; *s >= '0' && *s <= '9'; s++)
			v = v * 10u + (unsigned)(*s - '0');
		if (v > 0u)
			times = v;
	}

	int avg = adc_read_avg(DT_ADC1, POT_CHANNEL, times);

	if (avg < 0) {
		printk("adc: read failed (%d)\n", avg);
		return;
	}

	int mv = ((int32_t)avg * 3300 + 4095 / 2) / 4095;
	int oneshot_mv = adc_read_mv(DT_ADC1, POT_CHANNEL);

	if (oneshot_mv < 0) {
		printk("adc: ch%u avg=%d (%d mV), mv read failed (%d)\n", POT_CHANNEL, avg, mv,
		       oneshot_mv);
		return;
	}

	printk("adc: ch%u avg of %u = %d raw (~%d mV); one-shot = %d mV\n", POT_CHANNEL, times, avg,
	       mv, oneshot_mv);
}

EAS_SHELL_CMD_ADD(adc, adc_cmd, "adc [times|watch [ms]]: read the potentiometer, or watch it live");
