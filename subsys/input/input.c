/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Input event bus
 *
 * The listener registry and the report path behind
 * include/eas/input.h.  Deliberately minimal: a fixed-size listener
 * table walked on every report (the listener count is a handful and
 * reports happen at human speed, so there is nothing to optimize).
 */

#include <eas/config.h>
#include <eas/input.h>
#include <stddef.h>

static struct input_listener g_listeners[CONFIG_INPUT_MAX_LISTENERS];

int input_listener_register(input_listener_fn fn, void *user_data)
{
	if (fn == NULL)
		return -EINVAL;

	for (unsigned int i = 0; i < CONFIG_INPUT_MAX_LISTENERS; i++) {
		if (g_listeners[i].fn != NULL)
			continue;

		g_listeners[i].fn = fn;
		g_listeners[i].user_data = user_data;
		return 0;
	}
	return -ENOSPC;
}

int input_listener_unregister(input_listener_fn fn, void *user_data)
{
	if (fn == NULL)
		return -EINVAL;

	for (unsigned int i = 0; i < CONFIG_INPUT_MAX_LISTENERS; i++) {
		if (g_listeners[i].fn != fn || g_listeners[i].user_data != user_data)
			continue;

		/* Concurrent input_report() walks the table unlocked:
		 * clear user_data first and publish fn = NULL last, so
		 * a report either calls the listener with a valid fn
		 * or skips the slot entirely. */
		g_listeners[i].user_data = NULL;
		g_listeners[i].fn = NULL;
		return 0;
	}
	return -ENOENT;
}

int input_report(const struct device *dev, uint8_t type, uint16_t code, int16_t value)
{
	struct input_event evt = {
		.dev = dev,
		.type = type,
		.code = code,
		.value = value,
	};
	int notified = 0;

	for (unsigned int i = 0; i < CONFIG_INPUT_MAX_LISTENERS; i++) {
		if (g_listeners[i].fn == NULL)
			continue;

		g_listeners[i].fn(&evt, g_listeners[i].user_data);
		notified++;
	}
	return notified;
}
