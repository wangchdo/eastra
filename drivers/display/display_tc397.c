/* SPDX-License-Identifier: Apache-2.0
 * Bridge framing and ILI9341 initialization adapted from
 * EWYan/zephyr samples/boards/infineon/tc397_tft_lcd at 46820714cdfd.
 */
#include <eas/arch.h>
#include <eas/thread.h>
#include "display_tc397_prv.h"
#include "tricore.h"

static uintptr_t port_base(struct tc397_pin pin)
{
	return 0xf003a000u + (uint32_t)pin.port * 0x100u;
}

static void pin_write(struct tc397_pin pin, bool high)
{
	tc_write32(port_base(pin) + 4, 1u << (pin.pin + (high ? 0 : 16)));
}

static void pin_output(struct tc397_pin pin)
{
	uintptr_t reg = port_base(pin) + 0x10u + (pin.pin / 4u) * 4u;
	unsigned int shift = (pin.pin % 4u) * 8u;
	unsigned int key = arch_irq_lock();

	tc_write32(reg, (tc_read32(reg) & ~(0xf8u << shift)) | (0x80u << shift));
	arch_irq_restore(key);
}

static inline void bus_delay(void)
{
	__asm__ volatile("nop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop\n\tnop" : : : "memory");
}

static void bus_bits(const struct display_tc397_config *cfg, uint32_t value, unsigned int bits)
{
	for (int bit = (int)bits - 1; bit >= 0; bit--) {
		pin_write(cfg->mosi, (value & (1u << bit)) != 0);
		bus_delay();
		pin_write(cfg->sclk, true);
		bus_delay();
		pin_write(cfg->sclk, false);
		bus_delay();
	}
}

static void bus_begin(const struct display_tc397_config *cfg, uint8_t command)
{
	pin_write(cfg->sclk, false);
	pin_write(cfg->cs, false);
	bus_delay();
	bus_bits(cfg, 0x100u | command, 10);
}

static void bus_end(const struct display_tc397_config *cfg)
{
	/* Bridge pipeline flush, then one SCLK pulse with chip-select high. */
	bus_bits(cfg, 0, 16);
	pin_write(cfg->cs, true);
	bus_delay();
	pin_write(cfg->sclk, true);
	bus_delay();
	pin_write(cfg->sclk, false);
	bus_delay();
}

static void command(const struct display_tc397_config *cfg, uint8_t cmd, const uint8_t *data,
		    size_t count)
{
	bus_begin(cfg, cmd);
	for (size_t i = 0; i < count; i++)
		bus_bits(cfg, data[i], 16);
	bus_end(cfg);
}

static int display_tc397_on(const struct device *dev)
{
	const struct display_tc397_config *cfg = dev->config;

	command(cfg, 0x29, NULL, 0);
	pin_write(cfg->backlight, true);
	return 0;
}

static int display_tc397_off(const struct device *dev)
{
	const struct display_tc397_config *cfg = dev->config;

	pin_write(cfg->backlight, false);
	command(cfg, 0x28, NULL, 0);
	return 0;
}

static int display_tc397_info(const struct device *dev, struct display_info *info)
{
	const struct display_tc397_config *cfg = dev->config;

	if (!(dev->state & EAS_DEVICE_STATE_READY))
		return -ENODEV;
	info->width = cfg->width;
	info->height = cfg->height;
	return 0;
}

static int display_tc397_window(const struct device *dev, uint16_t x0, uint16_t y0, uint16_t x1,
				uint16_t y1)
{
	const struct display_tc397_config *cfg = dev->config;
	struct display_tc397_data *data = dev->data;

	data->window_valid = false;
	if (x1 < x0 || y1 < y0 || x1 >= cfg->width || y1 >= cfg->height)
		return -EINVAL;
	data->x0 = x0;
	data->y0 = y0;
	data->x1 = x1;
	data->y1 = y1;
	data->window_valid = true;
	return 0;
}

static int display_tc397_write(const struct device *dev, const uint16_t *pixels, size_t count)
{
	const struct display_tc397_config *cfg = dev->config;
	struct display_tc397_data *data = dev->data;

	if (!(dev->state & EAS_DEVICE_STATE_READY))
		return -ENODEV;
	if (!data->window_valid || pixels == NULL ||
	    count != (size_t)(data->x1 - data->x0 + 1) * (data->y1 - data->y0 + 1))
		return -EINVAL;
	uint8_t x[] = {data->x0 >> 8, data->x0, data->x1 >> 8, data->x1};
	uint8_t y[] = {data->y0 >> 8, data->y0, data->y1 >> 8, data->y1};

	/* A single LVGL thread owns this panel. No chip-select is held across
	 * API calls, and interrupts may preempt any bit of the clocked bus. */
	command(cfg, 0x2a, x, sizeof(x));
	command(cfg, 0x2b, y, sizeof(y));
	bus_begin(cfg, 0x2c);
	for (size_t i = 0; i < count; i++)
		bus_bits(cfg, pixels[i], 16);
	bus_end(cfg);
	data->window_valid = false;
	return 0;
}

int display_tc397_init(struct device *dev)
{
	const struct display_tc397_config *cfg = dev->config;
	static const struct {
		uint8_t cmd, count;
		uint8_t data[15];
	} sequence[] = {
		{0xcf, 3, {0x00, 0x83, 0x30}},
		{0xed, 4, {0x64, 0x03, 0x12, 0x81}},
		{0xe8, 3, {0x85, 0x00, 0x78}},
		{0xcb, 5, {0x39, 0x2c, 0x00, 0x34, 0x02}},
		{0xf7, 1, {0x20}},
		{0xea, 2, {0x00, 0x00}},
		{0xc0, 1, {0x19}},
		{0xc1, 1, {0x11}},
		{0xc5, 2, {0x31, 0x3c}},
		{0xc7, 1, {0xb0}},
		{0x36, 1, {0x68}},
		{0x3a, 1, {0x55}},
		{0xb1, 2, {0x00, 0x17}},
		{0xb6, 2, {0x0a, 0xa2}},
		{0xf6, 2, {0x01, 0x30}},
		{0xf2, 1, {0x00}},
		{0x26, 1, {0x01}},
		{0xe0,
		 15,
		 {0x0f, 0x26, 0x22, 0x0a, 0x10, 0x0a, 0x4c, 0xca, 0x36, 0x00, 0x15, 0x00, 0x10,
		  0x10, 0x00}},
		{0xe1,
		 15,
		 {0x00, 0x19, 0x1b, 0x05, 0x0f, 0x05, 0x33, 0x35, 0x49, 0x0f, 0x1f, 0x0f, 0x3f,
		  0x3f, 0x0f}},
	};

	if (dev->state & EAS_DEVICE_STATE_READY)
		return 0;
	if (cfg->width != 320 || cfg->height != 240)
		return -EINVAL;
	if (cfg->cs.pin > 15 || cfg->sclk.pin > 15 || cfg->mosi.pin > 15 ||
	    cfg->backlight.pin > 15 || cfg->cs.port > 40 || cfg->sclk.port > 40 ||
	    cfg->mosi.port > 40 || cfg->backlight.port > 40)
		return -EINVAL;
	pin_write(cfg->cs, true);
	pin_write(cfg->sclk, false);
	pin_write(cfg->mosi, false);
	pin_write(cfg->backlight, false);
	pin_output(cfg->cs);
	pin_output(cfg->sclk);
	pin_output(cfg->mosi);
	pin_output(cfg->backlight);
	command(cfg, 0x01, NULL, 0);
	eas_thread_sleep(5);
	for (size_t i = 0; i < sizeof(sequence) / sizeof(sequence[0]); i++)
		command(cfg, sequence[i].cmd, sequence[i].data, sequence[i].count);
	command(cfg, 0x11, NULL, 0);
	eas_thread_sleep(120);
	display_tc397_on(dev);
	eas_thread_sleep(20);
	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

const struct display_driver_ops display_tc397_ops = {
	.on = display_tc397_on,
	.off = display_tc397_off,
	.get_info = display_tc397_info,
	.set_window = display_tc397_window,
	.write = display_tc397_write,
};
