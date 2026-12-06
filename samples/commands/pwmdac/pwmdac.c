/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief PWM DAC sample
 *
 * Registers the 'pwmdac' shell command -- the official demo's PWM
 * DAC experiment (experiment 23): a fast fixed-period PWM whose duty
 * cycle is the DAC code, Vout = pulse / 256 * 3.3 V, measured
 * back through the ADC:
 *
 *   pwmdac [mv]      set the output to <mv> millivolts (default
 *                    1650) and print theory vs ADC-measured
 *   pwmdac sweep     walk 0..3300 mV in 330 mV steps, measuring
 *                    at every step (any key stops)
 *
 * TIM9_CH2 on PA3 (the Explorer's PWM DAC pin) runs 256 ticks
 * per period: 8 bits of duty resolution at 656 kHz (the 168 MHz
 * APB2 timer clock / 256).  The board's RC filter only feeds the
 * audio codec (P1 -> LINEIN); the header pin carries the raw
 * waveform, so the sample measures it the sampling way -- the
 * mean of many conversions on a fast square wave tracks its duty
 * cycle (200 averages keep the reading smooth to a few tens of
 * millivolts).
 *
 * Wiring (one dupont wire, per the official demo's readme):
 * P4's PA3(RX) pin to P11's STM_ADC pin (PA5 / ADC1_IN5), with
 * P4's PA3 row unjumped so the RS232/RS485 transceivers keep
 * their hands off the pin.
 */

#include <string.h>

#include <eas/console.h>
#include <eas/drivers/adc.h>
#include <eas/drivers/hwtimer.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <generated/dt_devices.h>

/* The Explorer PWM DAC pin: TIM9_CH2 on PA3, measured by ADC1_IN5. */
#define DAC_DEVICE      DT_TIM9
#define DAC_CHANNEL     2u
#define DAC_PERIOD      256u  /* ticks per PWM period: 8-bit duty    */
#define DAC_MAX_MV      3300u /* full duty = 3.3 V                   */
#define ADC_DEVICE      DT_ADC1
#define ADC_CHANNEL     5u
#define MEAS_TIMES      200u /* conversions averaged per reading    */
#define SWEEP_STEP_MV   330u
#define SWEEP_SETTLE_MS 100u
#define DEFAULT_MV      1650u

/* The kernel libc has no stdlib: parse decimal by hand. */
static unsigned parse_dec(const char *s)
{
	unsigned v = 0u;

	for (; *s >= '0' && *s <= '9'; s++)
		v = v * 10u + (unsigned)(*s - '0');
	return v;
}

/** Set the DAC code from a millivolt request; @return the code
 *  actually reached, in millivolts (rounded), or a negative errno. */
static int dac_set(unsigned mv)
{
	if (mv > DAC_MAX_MV)
		mv = DAC_MAX_MV;

	uint32_t pulse = (mv * DAC_PERIOD + DAC_MAX_MV / 2u) / DAC_MAX_MV;
	int rc = timer_pwm_set(DAC_DEVICE, DAC_CHANNEL, DAC_PERIOD, pulse);

	if (rc != 0)
		return rc;

	return (int)((pulse * DAC_MAX_MV + DAC_PERIOD / 2u) / DAC_PERIOD);
}

/** Average the pin through the ADC; @return millivolts or a
 *  negative errno. */
static int dac_measure(void)
{
	int avg = adc_read_avg(ADC_DEVICE, ADC_CHANNEL, MEAS_TIMES);

	if (avg < 0)
		return avg;

	/* 12-bit raw average -> millivolts (vref 3300 from the DT). */
	return ((int32_t)avg * 3300 + 4095 / 2) / 4095;
}

static int dac_report(unsigned mv)
{
	int real = dac_set(mv);
	int meas;

	if (real < 0) {
		printk("pwmdac: set failed (%d)\n", real);
		return real;
	}

	meas = dac_measure();
	if (meas < 0) {
		printk("pwmdac: code %d mV, measure failed (%d)\n", real, meas);
		return meas;
	}

	printk("pwmdac: set %4u mV -> code %4d mV, adc %4d mV\n", mv, real, meas);
	return 0;
}

static void pwmdac_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc >= 2u && strcmp(argv[1], "sweep") == 0) {
		printk("pwmdac: sweeping 0..3300 mV, any key stops\n");

		for (unsigned mv = 0u;; mv += SWEEP_STEP_MV) {
			int rc = dac_report(mv);

			if (rc != 0)
				return;
			if (mv >= DAC_MAX_MV)
				return;

			eas_thread_sleep(SWEEP_SETTLE_MS);

			uint8_t key;

			if (console_poll(&key, sizeof(key)) > 0)
				return;
		}
	}

	unsigned mv = DEFAULT_MV;

	if (argc >= 2u)
		mv = parse_dec(argv[1]);

	dac_report(mv);
}

EAS_SHELL_CMD_ADD(pwmdac, pwmdac_cmd,
		  "pwmdac [mv|sweep]: PWM DAC on TIM9_CH2 (PA3), read back on ADC1_IN5 (PA5)");
