/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief PWM output sample
 *
 * Registers the 'pwm' shell command on the board's wired PWM
 * channel (TIM14_CH1, PF9 on the Explorer -- the official demo's
 * PWM output experiment, experiment 9-2, which drives LED0 through this
 * exact timer/pin pairing):
 *
 *   pwm [pct] [hz]    drive the channel at <hz> with <pct> percent
 *                     duty (defaults 50 %, 2 kHz); the duty shows
 *                     directly as LED0 brightness (the channel is
 *                     polarity-low for the active-low LED, so a
 *                     larger pct really is brighter), and with a
 *                     header jumper from PF9 to PA0 'timer cap'
 *                     measures the waveform with TIM2
 *
 * The command drives the channel through timer_pwm_set_hz(): the
 * wrapper does the tick math from timer_freq_get(), so the caller
 * names hertz and duty.  The PWM group runs the shared prescaler
 * at zero, so on the 16-bit TIM14 the period must fit the reload
 * -- reachable frequencies span roughly 1.3 kHz to tens of kHz
 * with sensible duty resolution; out-of-range requests fail in
 * the driver with -EINVAL.
 *
 * Note: 'blink' drives PF9 as plain GPIO -- run one or the other,
 * not both.
 */

#include <eas/drivers/hwtimer.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#include <generated/dt_devices.h>

#define PWM_DEVICE  DT_TIM14
#define PWM_CHANNEL 1u
#define DEFAULT_PCT 50u
#define DEFAULT_HZ  2000u

/* The kernel libc has no stdlib: parse decimal by hand. */
static unsigned parse_dec(const char *s)
{
	unsigned v = 0u;

	for (; *s >= '0' && *s <= '9'; s++)
		v = v * 10u + (unsigned)(*s - '0');
	return v;
}

static void pwm_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	unsigned pct = DEFAULT_PCT;
	unsigned hz = DEFAULT_HZ;

	if (argc >= 2u) {
		pct = parse_dec(argv[1]);
		if (pct > 100u)
			pct = 100u;
	}
	if (argc >= 3u)
		hz = parse_dec(argv[2]);

	int rc = timer_pwm_set_hz(PWM_DEVICE, PWM_CHANNEL, hz, (uint8_t)pct);

	if (rc != 0) {
		printk("pwm: set failed (%d)\n", rc);
		return;
	}

	printk("pwm: ch%u %u Hz, %u%% duty\n", PWM_CHANNEL, hz, pct);
}

EAS_SHELL_CMD_ADD(pwm, pwm_cmd,
		  "pwm [pct] [hz]: drive TIM14_CH1 (PF9/LED0) with a PWM square wave");
