/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Timer periodic-interrupt / pulse-capture / pulse-count sample
 *
 * Registers the 'timer' shell command (the official demos'
 * general-timer interrupt experiment experiment 9-1, the input capture of
 * experiment 9-3 and the pulse counting of experiment 9-4, on the Explorer's
 * devicetree timers):
 *
 *   timer [sec]     arm a 1 s update period on TIM3 and count the
 *                   callbacks for <sec> seconds (default 3); the
 *                   counted updates should match the seconds
 *   timer cap [sec] measure pulses on TIM2_CH1 (PA0) for <sec>
 *                   seconds and print the period and high level of
 *                   the last pulse.  PA0 is the WK_UP button line,
 *                   so pressing WK_UP measures the button pulse the
 *                   way the official experiment 9-3 does; with 'pwm' (PA6)
 *                   jumpered over to PA0 the command instead
 *                   measures the known PWM -- the experiment 10-4 loopback
 *   timer count [sec] count rising edges on TIM2_CH1 (PA0) for
 *                   <sec> seconds (experiment 9-4)
 *
 * The first is the counter group of the timer API: the driver
 * picks prescaler and reload for the requested period, and the
 * callback fires from interrupt context every overflow.  The
 * second is the capture group: one capture channel measures the
 * high level and the period per cycle (flipping its polarity in
 * interrupt context), in timer input-clock ticks which the command
 * converts through timer_freq_get().  The third is the
 * external-clock counting group.
 */

#include <string.h>

#include <eas/drivers/hwtimer.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <generated/dt_devices.h>

#define TICK_PERIOD_US  1000000u /* one update per second */
#define DEFAULT_SECONDS 3u

/* The kernel libc has no stdlib: parse decimal by hand. */
static unsigned parse_dec(const char *s)
{
	unsigned v = 0u;

	for (; *s >= '0' && *s <= '9'; s++)
		v = v * 10u + (unsigned)(*s - '0');
	return v;
}

static volatile unsigned g_ticks;

static void timer_tick(const struct device *dev, void *user)
{
	(void)dev;
	(void)user;

	g_ticks++;
}

static void tick_cmd(unsigned seconds)
{
	g_ticks = 0u;

	int rc = timer_callback_set(DT_TIM3, timer_tick, NULL);

	if (rc != 0) {
		printk("timer: callback_set failed (%d)\n", rc);
		return;
	}

	rc = timer_start(DT_TIM3, TICK_PERIOD_US);
	if (rc != 0) {
		printk("timer: start failed (%d)\n", rc);
		return;
	}

	printk("timer: ticking every %u ms for %u s...\n", TICK_PERIOD_US / 1000u, seconds);
	eas_thread_sleep(seconds * 1000u);

	timer_stop(DT_TIM3);
	timer_callback_set(DT_TIM3, NULL, NULL);

	/* One part-per-thousand of prescaler rounding is normal:
	 * the reload is an integer number of prescaled ticks. */
	printk("timer: %u updates in %u s (expected ~%u)\n", g_ticks, seconds, seconds);
}

/* Latest captured pulse; the callback copies it in interrupt
 * context and the command prints it afterwards. */
static volatile bool g_cap_valid;
static volatile struct timer_capture g_cap;

static void cap_tick(const struct device *dev, const struct timer_capture *cap, void *user)
{
	(void)dev;
	(void)user;

	g_cap = *cap;
	g_cap_valid = true;
}

static void cap_cmd(unsigned seconds)
{
	g_cap_valid = false;

	int rc = timer_capture_start(DT_TIM2, cap_tick, NULL);

	if (rc != 0) {
		printk("timer: capture_start failed (%d)\n", rc);
		return;
	}

	printk("timer: measuring pulses on PA0 (TIM2_CH1) for %u s\n", seconds);
	eas_thread_sleep(seconds * 1000u);

	timer_capture_stop(DT_TIM2);

	if (!g_cap_valid) {
		printk("timer: no pulse captured\n");
		return;
	}

	/* Ticks -> time through the timer input clock. */
	uint64_t freq = timer_freq_get(DT_TIM2);
	uint64_t period_us = (uint64_t)g_cap.period * 1000000u / freq;
	uint64_t high_us = (uint64_t)g_cap.high * 1000000u / freq;
	unsigned duty =
		g_cap.period != 0u ? (unsigned)((uint64_t)g_cap.high * 100u / g_cap.period) : 0u;

	printk("timer: period %u us, high %u us (duty %u%%)\n", (unsigned)period_us,
	       (unsigned)high_us, duty);
}

/* experiment 9-4: external-clock pulse counting on the same line. */
static void count_cmd(unsigned seconds)
{
	int rc = timer_count_start(DT_TIM2);

	if (rc != 0) {
		printk("timer: count_start failed (%d)\n", rc);
		return;
	}

	printk("timer: counting pulses on PA0 (TIM2_CH1) for %u s\n", seconds);
	eas_thread_sleep(seconds * 1000u);

	uint32_t count = timer_count_get(DT_TIM2);

	timer_count_stop(DT_TIM2);
	printk("timer: %u pulses\n", count);
}

static void timer_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	unsigned seconds = DEFAULT_SECONDS;
	void (*sub_cmd)(unsigned) = NULL;

	if (argc >= 2u) {
		if (strcmp(argv[1], "cap") == 0) {
			sub_cmd = cap_cmd;
		} else if (strcmp(argv[1], "count") == 0) {
			sub_cmd = count_cmd;
		}

		if (sub_cmd != NULL) {
			if (argc >= 3u) {
				seconds = parse_dec(argv[2]);
				if (seconds == 0u)
					seconds = DEFAULT_SECONDS;
			}
			sub_cmd(seconds);
			return;
		}

		seconds = parse_dec(argv[1]);
		if (seconds == 0u)
			seconds = DEFAULT_SECONDS;
	}

	tick_cmd(seconds);
}

EAS_SHELL_CMD_ADD(timer, timer_cmd,
		  "timer [sec]: count 1 s update interrupts for <sec> seconds\n"
		  "timer cap [sec]: measure pulses on PA0 (TIM2_CH1) for <sec> seconds\n"
		  "timer count [sec]: count pulses on PA0 (TIM2_CH1) for <sec> seconds");
