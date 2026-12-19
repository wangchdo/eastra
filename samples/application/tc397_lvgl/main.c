/* SPDX-License-Identifier: Apache-2.0 */
#include <eas/arch.h>
#include <eas/clock.h>
#include <eas/kernel.h>
#include <eas/sched.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <generated/dt_devices.h>
#include "lvgl.h"
#include "port.h"
#include "tricore.h"

static lv_obj_t *uptime_label;
static lv_obj_t *load_label;
static lv_obj_t *progress;

static void refresh(lv_timer_t *timer)
{
	(void)timer;
	uint32_t seconds = eas_tick_get() / CONFIG_TICKS_PER_SEC;

	lv_label_set_text_fmt(uptime_label, "Uptime  %lu s", (unsigned long)seconds);
	lv_label_set_text_fmt(load_label, "CPU load  %u%%", eas_cpu_load_pct());
	lv_bar_set_value(progress, (int32_t)(seconds % 11) * 10, LV_ANIM_ON);
}

static void make_ui(void)
{
	lv_obj_t *screen = lv_screen_active();

	lv_obj_set_style_bg_color(screen, lv_color_hex(0x102033), 0);
	lv_obj_set_style_text_color(screen, lv_color_hex(0xe7f0fa), 0);
	lv_obj_t *title = lv_label_create(screen);

	lv_label_set_text(title, "eastra + LVGL");
	lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
	lv_obj_align(title, LV_ALIGN_TOP_MID, 0, 20);
	lv_obj_t *subtitle = lv_label_create(screen);

	lv_label_set_text(subtitle, "AURIX TC397 / TriCore CPU0");
	lv_obj_align(subtitle, LV_ALIGN_TOP_MID, 0, 55);
	uptime_label = lv_label_create(screen);
	lv_obj_align(uptime_label, LV_ALIGN_TOP_LEFT, 28, 100);
	load_label = lv_label_create(screen);
	lv_obj_align(load_label, LV_ALIGN_TOP_LEFT, 28, 128);
	progress = lv_bar_create(screen);
	lv_obj_set_size(progress, 264, 18);
	lv_obj_align(progress, LV_ALIGN_BOTTOM_MID, 0, -48);
	lv_obj_set_style_bg_color(progress, lv_color_hex(0x38c7ad), LV_PART_INDICATOR);
	lv_obj_t *footer = lv_label_create(screen);

	lv_label_set_text(footer, "320 x 240 RGB565  |  STM tick");
	lv_obj_align(footer, LV_ALIGN_BOTTOM_MID, 0, -16);
	refresh(NULL);
	lv_timer_create(refresh, 250, NULL);
}

int main(void)
{
	int rc = lvgl_port_start(DT_LCD, NULL, make_ui);

	if (rc != 0) {
		printk("[tc397_lvgl] start failed: %d\n", rc);
		return rc;
	}
	printk("[tc397_lvgl] started, UART 115200 8N1\n");
	/* D107/P13.0 active-low: independent thread heartbeat while LVGL renders. */
	unsigned int key = arch_irq_lock();

	tc_write32(0xf003ad10u, (tc_read32(0xf003ad10u) & ~0xf8u) | 0x80u);
	arch_irq_restore(key);
	for (unsigned int count = 0;; count++) {
		tc_write32(0xf003ad04u, 1u << ((count & 1u) ? 0 : 16));
		eas_thread_sleep(500);
	}
}
