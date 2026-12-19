/* SPDX-License-Identifier: Apache-2.0 */
#ifndef EAS_DISPLAY_TC397_PRV_H
#define EAS_DISPLAY_TC397_PRV_H
#include <eas/drivers/display.h>

struct tc397_pin {
	uint8_t port;
	uint8_t pin;
};
struct display_tc397_config {
	uint16_t width;
	uint16_t height;
	struct tc397_pin cs;
	struct tc397_pin sclk;
	struct tc397_pin mosi;
	struct tc397_pin backlight;
};
struct display_tc397_data {
	uint16_t x0, y0, x1, y1;
	bool window_valid;
};
extern const struct display_driver_ops display_tc397_ops;
int display_tc397_init(struct device *dev);
#define DISPLAY_TC397_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct display_tc397_config node##_cfg = {__VA_ARGS__}; \
	static struct display_tc397_data node##_data;                        \
	struct device node = {                                               \
		.name = (dev_name),                                          \
		.config = &node##_cfg,                                       \
		.data = &node##_data,                                        \
		.api = &display_tc397_ops,                                   \
		.init = display_tc397_init,                                  \
	}
#endif
