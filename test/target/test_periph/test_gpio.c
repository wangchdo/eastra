/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief "gpio" shell command -- exercise the GPIO driver
 *
 * Usage:
 *   gpio set <pin> <0|1>   configure as output and drive it
 *   gpio get <pin>         read the pin level
 *
 * Operates on the board's primary GPIO bank, selected by the @c gpio0
 * alias in board.dts (the label/alias stays board property, never
 * the driver's).  Examples:
 *
 *   - QEMU's raspi4b machine: GPLEV reads back the model's internal
 *     level copy, so "set 21 1" followed by "get 21" observes the
 *     output value; on real silicon GPIO21 sits on header pin 40 --
 *     an LED between it and GND lights with `gpio set 21 1`.
 *   - ALIENTEK Explorer (alias -> GPIOF): the user LEDs hang on
 *     PF9/PF10, active low -- `gpio set 9 0` lights LED0.
 */

#include <eas/config.h>
#include <eas/shell.h>
#include <eas/sys/printk.h>

#include <eas/device.h>
#include <eas/drivers/gpio.h>

#include <generated/dt_devices.h>
#include <string.h>

/* The kernel libc has no stdlib: parse decimal/hex (0x) by hand. */
static unsigned parse_pin(const char *s)
{
	unsigned v = 0;

	if (s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
		for (s += 2; *s; s++) {
			char c = *s;
			unsigned d = (c >= '0' && c <= '9')   ? (unsigned)(c - '0')
				     : (c >= 'a' && c <= 'f') ? (unsigned)(c - 'a' + 10)
				     : (c >= 'A' && c <= 'F') ? (unsigned)(c - 'A' + 10)
							      : 16u;
			if (d >= 16u)
				break;
			v = v * 16u + d;
		}
		return v;
	}
	for (; *s; s++) {
		if (*s < '0' || *s > '9')
			break;
		v = v * 10u + (unsigned)(*s - '0');
	}
	return v;
}

static void gpio_cmd(struct eas_shell_cmd *self, uint32_t argc, char *argv[])
{
	(void)self;

	const struct device *dev = DT_ALIAS_GPIO0;

	if (argc < 3) {
		printk("usage: gpio set <pin> <0|1> | gpio get <pin>\n");
		return;
	}

	unsigned pin = parse_pin(argv[2]);

	if (strcmp(argv[1], "set") == 0) {
		if (argc < 4) {
			printk("usage: gpio set <pin> <0|1>\n");
			return;
		}
		unsigned val = parse_pin(argv[3]);

		int rc = gpio_config(dev, pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
		if (rc != 0) {
			printk("gpio%u: config failed: %d\n", pin, rc);
			return;
		}
		rc = gpio_set(dev, pin, val != 0);
		if (rc != 0)
			printk("gpio%u: set failed: %d\n", pin, rc);
		else
			printk("gpio%u = %u\n", pin, val);
		return;
	}

	if (strcmp(argv[1], "get") == 0) {
		int rc = gpio_config(dev, pin, GPIO_DIR_INPUT, GPIO_PULL_NONE);
		if (rc != 0) {
			printk("gpio%u: config failed: %d\n", pin, rc);
			return;
		}
		int level = gpio_get(dev, pin);
		if (level < 0)
			printk("gpio%u: get failed: %d\n", pin, level);
		else
			printk("gpio%u = %d\n", pin, level);
		return;
	}

	printk("unknown sub-command '%s' (try 'help')\n", argv[1]);
}

EAS_SHELL_CMD_ADD(gpio, gpio_cmd, "GPIO: gpio set <pin> <0|1> | gpio get <pin>");
