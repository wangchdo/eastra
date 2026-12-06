/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GPIO keys (push buttons) input driver
 *
 * Polling gpio-keys driver modeled after Zephyr's input_gpio_keys,
 * scaled down to this kernel's primitives: a self-rescheduling
 * delayed work (kernel workqueue) samples every configured pin
 * every CONFIG_INPUT_POLL_MS ticks.  A sampled level that differs
 * from the debounced one enters a pending state; the next poll
 * re-reads the pin and only a matching second sample is reported
 * -- two consecutive agrees = stable, so every bounce shorter
 * than one poll interval is filtered and the reported level is
 * always a confirmed steady state.
 *
 * The scan (and therefore the input listeners it notifies) runs
 * in workqueue thread context: GPIO reads and listener callbacks
 * keep the tick ISR and its critical section out of the path.
 *
 * Buttons are described in the device tree as one gpio-keys instance
 * with per-button child nodes (see gpio_keys.dt.jinja2); the driver
 * is hardware-independent -- it only speaks the generic gpio_* API.
 */

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <eas/input.h>
#include <eas/work.h>
#include <stddef.h>
#include <stdint.h>

#include "gpio_keys_prv.h"

static inline const struct gpio_keys_config *cfg_of(const struct device *dev)
{
	return (const struct gpio_keys_config *)dev->config;
}

/** Sample one button and normalize for polarity.  @return 0/1, or
 *  -1 on a read error. */
static int gpio_keys_sample(const struct gpio_keys_button *b)
{
	int level = gpio_get(b->port, b->pin);

	if (level < 0)
		return -1;
	return b->active_low ? !level : level;
}

/** One poll over all buttons: sample, debounce, report confirmed
 *  changes.  Runs in the kernel workqueue (thread) context.  The
 *  delayed work is one-shot: this callback re-schedules itself at
 *  the end. */
static void gpio_keys_scan(void *arg)
{
	const struct device *dev = arg;
	const struct gpio_keys_config *cfg = cfg_of(dev);
	struct gpio_keys_data *data = dev->data;

	for (unsigned int i = 0; i < cfg->num_buttons; i++) {
		int level = gpio_keys_sample(&cfg->buttons[i]);

		if (level < 0)
			continue;

		if (level == data->level[i]) {
			/* Agrees with the debounced level: any pending
			 * observation was a bounce. */
			data->pending[i] = -1;
			continue;
		}

		if (level == data->pending[i]) {
			/* Same raw level as last poll: two consecutive
			 * samples agree -- the change is real. */
			data->level[i] = (int16_t)level;
			data->pending[i] = -1;
			input_report(dev, INPUT_EV_KEY, (uint16_t)i, (int16_t)level);
			continue;
		}

		/* First divergent sample: park it, wait one poll for
		 * confirmation. */
		data->pending[i] = (int16_t)level;
	}

	/* Re-schedule: delayed work is one-shot. */
	eas_dwork_schedule(&data->dwork, CONFIG_INPUT_POLL_MS);
}

static int gpio_keys_enable(const struct device *dev)
{
	struct gpio_keys_data *data = dev->data;

	eas_dwork_schedule(&data->dwork, CONFIG_INPUT_POLL_MS);
	return 0;
}

int gpio_keys_device_init(struct device *dev)
{
	const struct gpio_keys_config *cfg = cfg_of(dev);
	struct gpio_keys_data *data = dev->data;

	if (dev == NULL || cfg == NULL || cfg->num_buttons == 0 ||
	    cfg->num_buttons > CONFIG_GPIO_KEYS_MAX_BUTTONS)
		return -1;

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	for (unsigned int i = 0; i < cfg->num_buttons; i++) {
		/* Button pins: GPIO input with the wiring's pull
		 * (active-low buttons need the pull-up). */
		const struct gpio_keys_button *b = &cfg->buttons[i];

		gpio_config(b->port, b->pin, GPIO_DIR_INPUT,
			    b->active_low ? GPIO_PULL_UP : GPIO_PULL_DOWN);

		int level = gpio_keys_sample(b);

		if (level < 0)
			return -1;
		data->level[i] = (int16_t)level;
		data->pending[i] = -1;
	}

	eas_dwork_init(&data->dwork, gpio_keys_scan, dev);
	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

const struct input_driver_ops gpio_keys_driver_ops = {
	.enable = gpio_keys_enable,
};
