/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "button" shell command -- gpio-keys input demo
 *
 * Registers an input listener and starts the board's gpio-keys
 * device, then drains its event ring from the shell thread: every
 * press/release of KEY0/KEY1/KEY2/WK_UP prints a line.  The output
 * doubles as the serial-port proof of the whole chain: pin
 * sampling, debounce and the input event bus.
 *
 * The listener itself only copies the event into a small ring --
 * input_report() fires in the gpio-keys scan-timer (interrupt)
 * context, where printing is not allowed (a full console TX ring
 * would block the "thread" that is not there).
 */

#include <stdint.h>

#include <eas/drivers/gpio.h>
#include <eas/input.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>

#include <generated/dt_devices.h>

#define EVT_RING_SIZE 16u

static struct input_event evt_ring[EVT_RING_SIZE];
static volatile unsigned evt_wr;
static volatile unsigned evt_rd;
static volatile unsigned button_events;

/** Listener context (scan timer): stash the event, touch nothing
 *  that can block. */
static void button_listener(const struct input_event *evt, void *user_data)
{
	(void)user_data;

	if (evt->type != INPUT_EV_KEY || evt->code >= 4u)
		return;

	button_events++;
	evt_ring[evt_wr % EVT_RING_SIZE] = *evt;
	evt_wr++;
}

static void button_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;
	(void)argc;
	(void)argv;

	printk("button: listening on %s for 10 s -- press KEY0/KEY1/KEY2/WK_UP\n",
	       DT_BUTTONS->name);

	if (input_listener_register(button_listener, NULL) != 0) {
		printk("button: listener registry full\n");
		return;
	}

	if (DT_BUTTONS_INIT() != 0) {
		printk("button: device init failed\n");
		input_listener_unregister(button_listener, NULL);
		return;
	}

	if (input_enable(DT_BUTTONS) != 0) {
		printk("button: enable failed\n");
		input_listener_unregister(button_listener, NULL);
		return;
	}

	static const char *const names[] = {"key0", "key1", "key2", "wakeup"};
	unsigned deadline = 100u; /* 100 x 100 ms = 10 s */

	evt_rd = evt_wr = 0;
	button_events = 0;

	while (deadline-- > 0) {
		eas_thread_sleep(100);
		while (evt_rd != evt_wr) {
			const struct input_event *e = &evt_ring[evt_rd % EVT_RING_SIZE];

			printk("button: %s %s\n", names[e->code],
			       e->value ? "pressed" : "released");
			evt_rd++;
		}
	}
	printk("button: %u events in 10 s\n", button_events);

	/* One listener per run: without the unregister every rerun
	 * would stack another copy and report each event twice, three
	 * times, ... (the registry has no dedup). */
	input_listener_unregister(button_listener, NULL);
}

EAS_SHELL_CMD_ADD(button, button_cmd, "button: listen for KEY0/1/2 + WK_UP for 10 s");
