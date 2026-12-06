/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GT9xxx (GT9147/GT917S/GT1151/GT9271) capacitive touch driver
 *
 * Goodix single-chip capacitive controllers on an I2C bus, polled:
 * a self-rescheduling delayed work reads the status register, and
 * while its "data ready" bit is set fetches the first contact point
 * and reports it on the input event bus (INPUT_EV_ABS X/Y plus
 * INPUT_BTN_TOUCH).  Multi-touch points beyond the first are
 * available in the same register block but not modeled -- LVGL's
 * pointer indev needs one contact.
 *
 * Register sequences and the reset-time address selection follow
 * ALIENTEK's gt9xxx.c (Explorer touch examples): holding INT high
 * (input pull-up) while toggling RST selects the 0x14 7-bit
 * address; the status register must be cleared after every read or
 * the controller stops updating it.
 *
 * Coordinate mapping: the panel reports native-portrait axes, which
 * a rotated (landscape) display needs permuted and possibly
 * negated -- the DT's swap-axes / invert-x encode that transform
 * (the ATK-MD0430 800x480 landscape view is swap-axes = 1,
 * invert-x = 1: x = width - y_raw, y = x_raw).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <eas/drivers/i2c.h>
#include <eas/input.h>
#include <eas/log.h>
#include <eas/thread.h>
#include <eas/work.h>

#include "gt9xxx_prv.h"

EAS_LOG_REGISTER(gt9, CONFIG_GT9XXX_LOG_LEVEL);

/* Register map (16-bit addresses, big endian on the wire). */
#define GT9XXX_REG_CTRL   0x8040u /* 0x02 = soft reset               */
#define GT9XXX_REG_PID    0x8140u /* 4 ASCII product-id characters   */
#define GT9XXX_REG_STATUS 0x814Eu /* bit7 ready, bit3..0 point count */
#define GT9XXX_REG_TP1    0x8150u /* x_lo x_hi y_lo y_hi ...         */

static inline const struct gt9xxx_config *cfg_of(const struct device *dev)
{
	return (const struct gt9xxx_config *)dev->config;
}

static inline struct gt9xxx_data *data_of(const struct device *dev)
{
	return (struct gt9xxx_data *)dev->data;
}

static int gt9xxx_read(const struct device *dev, uint16_t reg, uint8_t *buf, size_t len)
{
	uint8_t addr[2] = {(uint8_t)(reg >> 8), (uint8_t)reg};

	return i2c_write_read(cfg_of(dev)->bus, cfg_of(dev)->addr, addr, sizeof(addr), buf, len);
}

static int gt9xxx_write(const struct device *dev, uint16_t reg, const uint8_t *buf, size_t len)
{
	uint8_t msg[2 + 8];

	if (len > sizeof(msg) - 2u)
		return -EINVAL;
	msg[0] = (uint8_t)(reg >> 8);
	msg[1] = (uint8_t)reg;
	for (size_t i = 0; i < len; i++)
		msg[2 + i] = buf[i];
	return i2c_write(cfg_of(dev)->bus, cfg_of(dev)->addr, msg, 2u + len);
}

/* ---------------- scan (workqueue context) ------------------------- */

static void gt9xxx_report(const struct device *dev, bool down, uint16_t x, uint16_t y)
{
	struct gt9xxx_data *d = data_of(dev);

	if (down) {
		if (!d->down || d->last_x != x || d->last_y != y) {
			/* Position before the press flag: the consumer
			 * sees a coherent (down, x, y) triple. */
			input_report(dev, INPUT_EV_ABS, INPUT_ABS_X, (int16_t)x);
			input_report(dev, INPUT_EV_ABS, INPUT_ABS_Y, (int16_t)y);
			input_report(dev, INPUT_EV_KEY, INPUT_BTN_TOUCH, 1);
			d->last_x = x;
			d->last_y = y;
		}
	} else if (d->down) {
		input_report(dev, INPUT_EV_KEY, INPUT_BTN_TOUCH, 0);
	}
	d->down = down;
}
/** Read and map TP1 into display coordinates; false on I2C error. */
static bool gt9xxx_read_point(const struct device *dev, uint16_t *x, uint16_t *y)
{
	const struct gt9xxx_config *cfg = cfg_of(dev);
	uint8_t point[4];

	if (gt9xxx_read(dev, GT9XXX_REG_TP1, point, sizeof(point)) != 0)
		return false;

	uint16_t x_raw = (uint16_t)(point[0] | ((uint16_t)point[1] << 8));
	uint16_t y_raw = (uint16_t)(point[2] | ((uint16_t)point[3] << 8));
	uint16_t mx, my;

	if (cfg->swap_axes) {
		mx = y_raw;
		my = x_raw;
	} else {
		mx = x_raw;
		my = y_raw;
	}
	if (cfg->invert_x)
		mx = (uint16_t)(cfg->width - 1u - mx);
	/* Panel-to-display affine calibration (per-mille scale +
	 * offset, fitted from a five-point bullseye calibration;
	 * identity by default). */
	mx = (uint16_t)(((unsigned)mx * cfg->cal_x_scale + (int)cfg->cal_x_offset + 500) / 1000u);
	my = (uint16_t)(((unsigned)my * cfg->cal_y_scale + (int)cfg->cal_y_offset + 500) / 1000u);
	/* Clamp: the mapped point may land one count past a panel edge. */
	if (mx >= cfg->width)
		mx = (uint16_t)(cfg->width - 1u);
	if (my >= cfg->height)
		my = (uint16_t)(cfg->height - 1u);
	*x = mx;
	*y = my;
	return true;
}

static void gt9xxx_scan(void *arg);

/** Reset-and-readdress sequence (defined with the init code). */
static void gt9xxx_reset_sequence(const struct device *dev);

static void gt9xxx_scan(void *arg)
{
	struct device *dev = arg;
	const struct gt9xxx_config *cfg = cfg_of(dev);
	struct gt9xxx_data *d = data_of(dev);
	uint8_t status;

	int rc = gt9xxx_read(dev, GT9XXX_REG_STATUS, &status, 1u);

	if (rc != 0) {
		/* Bus watchdog: this bus is occasionally flaky (a wedged
		 * stretch fails every read).  After a run of failures,
		 * re-run the reset/address sequence -- the controller
		 * revives and polling continues without a reboot. */
		if (++d->bus_fails >= 20u) {
			d->bus_fails = 0;
			d->contact = false;
			d->press_seen = false;
			EAS_LOG_WRN(gt9, "bus wedged, resetting controller");
			gt9xxx_reset_sequence(dev);
			gt9xxx_report(dev, false, 0, 0);
			eas_dwork_schedule(&d->dwork, cfg->poll_ms);
			return;
		}
	} else {
		d->bus_fails = 0;
		if ((status & 0x80u) != 0u) {
			/* New coordinate frame.  Clear the ready flag first:
			 * the controller freezes updates until the register
			 * reads back zero.  The frame is authoritative for the
			 * contact STATE: points >= 1 means touching (and
			 * carries the position), points == 0 means released.
			 * A stationary finger raises NO frames -- the previous
			 * state must persist between polls, so the chip's
			 * "buffer status" bit is a frame flag, not a presence
			 * flag. */
			uint8_t zero = 0;

			gt9xxx_write(dev, GT9XXX_REG_STATUS, &zero, 1u);

			unsigned int points = status & 0x0Fu;

			if (points >= 1u) {
				uint16_t x, y;

				if (gt9xxx_read_point(dev, &x, &y)) {
					d->cur_x = x;
					d->cur_y = y;
					if (!d->contact && !d->press_seen) {
						/* Stale-frame guard: the first
						 * frame(s) of a new press can
						 * carry the PREVIOUS gesture's
						 * position.  Swallow one, and
						 * on the confirming frame take
						 * a fresh read -- by then the
						 * chip has the real point. */
						d->press_seen = true;
					} else {
						if (!d->contact) {
							uint16_t fx, fy;

							if (gt9xxx_read_point(dev, &fx, &fy)) {
								d->cur_x = fx;
								d->cur_y = fy;
							}
							d->contact = true;
						} else if (d->cur_x > x + 120u ||
							   x > d->cur_x + 120u ||
							   d->cur_y > y + 120u ||
							   y > d->cur_y + 120u) {
							/* Teleport-sized jump:
							 * glitch frame or a real
							 * fast swipe; re-read and
							 * trust the settled
							 * value. */
							uint16_t fx, fy;

							if (gt9xxx_read_point(dev, &fx, &fy)) {
								d->cur_x = fx;
								d->cur_y = fy;
							}
						}
					}
				}
			} else {
				d->contact = false;
				d->press_seen = false;
			}
		}
	}
	/* No new frame: contact state (and position) persist. */

	gt9xxx_report(dev, d->contact, d->cur_x, d->cur_y);
	eas_dwork_schedule(&d->dwork, cfg->poll_ms);
}
static int gt9xxx_enable(const struct device *dev)
{
	struct gt9xxx_data *d = data_of(dev);

	/* Idempotent: a second enable (a calibration tool on top of a
	 * running UI, say) must not re-initialize the armed dwork --
	 * that would corrupt the timer list. */
	if (d->polling)
		return 0;
	d->polling = true;

	eas_dwork_init(&d->dwork, gt9xxx_scan, (struct device *)dev);
	eas_dwork_schedule(&d->dwork, cfg_of(dev)->poll_ms);
	return 0;
}

const struct input_driver_ops gt9xxx_driver_ops = {
	.enable = gt9xxx_enable,
};

/* ---------------- init / bus recovery -------------------------------- */

/** Reset-and-readdress sequence: INT high across the RST window
 *  lands the chip on the 0x14 7-bit address.  Used at init and,
 *  watchdog-style, whenever the bus has been wedged (a stretch of
 *  failed status reads) -- re-running it revives the controller
 *  without rebooting the board. */
static void gt9xxx_reset_sequence(const struct device *dev)
{
	const struct gt9xxx_config *cfg = cfg_of(dev);

	gpio_config(cfg->int_bank, cfg->int_pin, GPIO_DIR_INPUT, GPIO_PULL_UP);
	gpio_config(cfg->rst_bank, cfg->rst_pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);

	gpio_set(cfg->rst_bank, cfg->rst_pin, false);
	eas_thread_sleep(10);
	gpio_set(cfg->rst_bank, cfg->rst_pin, true);
	eas_thread_sleep(10);

	/* INT becomes a floating input; polling never looks at it. */
	gpio_config(cfg->int_bank, cfg->int_pin, GPIO_DIR_INPUT, GPIO_PULL_NONE);
	eas_thread_sleep(100);
}

int gt9xxx_device_init(struct device *dev)
{
	if (dev == NULL || cfg_of(dev) == NULL)
		return -1;

	const struct gt9xxx_config *cfg = cfg_of(dev);

	if (cfg->bus == NULL || cfg->int_bank == NULL || cfg->rst_bank == NULL)
		return -1;

	gt9xxx_reset_sequence(dev);

	uint8_t pid[4];

	if (gt9xxx_read(dev, GT9XXX_REG_PID, pid, sizeof(pid)) != 0) {
		EAS_LOG_ERR(gt9, "no response on i2c addr 0x%02x", cfg->addr);
		return -ENODEV;
	}
	bool pid_ok = true;

	for (unsigned int i = 0; i < sizeof(pid); i++)
		if (pid[i] < '0' || pid[i] > '9')
			pid_ok = false;
	if (!pid_ok) {
		EAS_LOG_ERR(gt9, "bad product id %02x %02x %02x %02x", pid[0], pid[1], pid[2],
			    pid[3]);
		return -ENODEV;
	}

	uint8_t reset = 0x02;

	gt9xxx_write(dev, GT9XXX_REG_CTRL, &reset, 1u);
	eas_thread_sleep(10);
	reset = 0x00;
	gt9xxx_write(dev, GT9XXX_REG_CTRL, &reset, 1u);

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
