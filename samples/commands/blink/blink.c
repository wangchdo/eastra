/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief LED blink sample
 *
 * Registers the 'blink' shell command: 'blink on' arms a kernel
 * tick timer (eas_timer) that alternates the board user LEDs
 * every CONFIG_SAMPLE_BLINK_PERIOD_MS milliseconds, 'blink off'
 * cancels it and leaves the LEDs dark.  The one-shot timer
 * re-arms itself in its callback (it runs in interrupt context,
 * so it only pokes GPIO registers); no thread and no stack --
 * the timer rides the kernel tick the scheduler already owns.
 *
 * The LEDs are driven straight through the generic GPIO API on
 * the board-defined pins (board.h).
 */

#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#include <eas/clock.h>
#include <eas/config.h>
#include <eas/timer.h>

#include <eas/drivers/gpio.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#include "board.h"

/* Explorer LEDs are active low: the lit level drives the pin low. */
#define BLINK_LEVEL_LIT  false
#define BLINK_LEVEL_DARK true

static struct eas_timer blink_timer;
static unsigned blink_lit_led;
static bool blink_ready;

/* Light @p lit_led (0/1), or neither when it matches no LED. */
static void blink_leds(unsigned lit_led)
{
	gpio_set(BOARD_LED_GPIO_DEV, BOARD_LED_0_PIN,
		 lit_led == 0u ? BLINK_LEVEL_LIT : BLINK_LEVEL_DARK);
	gpio_set(BOARD_LED_GPIO_DEV, BOARD_LED_1_PIN,
		 lit_led == 1u ? BLINK_LEVEL_LIT : BLINK_LEVEL_DARK);
}

/* Timer callback (interrupt context): trade the LEDs and take
 * the next turn -- the tick timer is one-shot, so periodic means
 * re-arming here. */
static void blink_tick(void *arg)
{
	(void)arg;

	blink_leds(blink_lit_led);
	blink_lit_led ^= 1u;
	eas_timer_start(&blink_timer, EAS_MS_TO_TICKS(CONFIG_SAMPLE_BLINK_PERIOD_MS));
}

/* One-time bring-up (idempotent): push-pull outputs, no pull --
 * the RCC gate already runs from the board bring-up. */
static void blink_setup(void)
{
	if (blink_ready)
		return;
	blink_ready = true;

	gpio_config(BOARD_LED_GPIO_DEV, BOARD_LED_0_PIN, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	gpio_config(BOARD_LED_GPIO_DEV, BOARD_LED_1_PIN, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	eas_timer_init(&blink_timer, blink_tick, NULL);
}

static void blink_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	if (argc != 2) {
		printk("usage: blink <on|off>\n");
		return;
	}

	if (strcmp(argv[1], "on") == 0) {
		blink_setup();
		blink_lit_led = 0u;
		eas_timer_start(&blink_timer, EAS_MS_TO_TICKS(CONFIG_SAMPLE_BLINK_PERIOD_MS));
		printk("blink: on\n");
	} else if (strcmp(argv[1], "off") == 0) {
		eas_timer_stop(&blink_timer);
		blink_leds(2u); /* both dark */
		printk("blink: off\n");
	} else {
		printk("usage: blink <on|off>\n");
	}
}

EAS_SHELL_CMD_ADD(blink, blink_cmd, "blink <on|off>: LED blink sample");
