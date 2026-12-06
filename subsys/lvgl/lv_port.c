/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief LVGL port: kernel plumbing and the run thread
 *
 * Owns every kernel contact point so LVGL itself stays pristine
 * (third_party/lvgl, pinned in the assembly manifest):
 *
 *   - lv_malloc_core/lv_free_core/lv_realloc_core over the kernel
 *     heap (LV_STDLIB_CUSTOM, see subsys/lvgl/lv_conf.h)
 *   - lv_tick_get via the kernel monotonic clock, lv_delay via
 *     eas_thread_sleep
 *   - display flush over the display API (window + RGB565 push)
 *     with the partial-mode draw buffer in the external FSMC SRAM
 *     (.ext_ram section: 1 MiB behind NE3, zero internal RAM cost)
 *   - pointer indev fed from the input event bus
 *
 * Concurrency model: exactly one thread calls into LVGL (the one
 * started here); touch events are captured by the listener into
 * port state and copied out in the indev read callback, which runs
 * on that same thread -- so no LVGL locking exists.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/display.h>
#include <eas/heap.h>
#include <eas/input.h>
#include <eas/mm.h>
#include <eas/sys/printk.h>
#include <eas/thread.h>
#include <eas/clock.h>

#include "port.h"
#include "lvgl.h"
#include <eas/log.h>
#include <eas/compiler.h>

EAS_LOG_REGISTER(lvgl, CONFIG_LVGL_LOG_LEVEL);

/* ---------------- draw buffer --------------------------------------- */

/* .ext_ram: NOLOAD section in the external FSMC SRAM (lscript.ld),
 * sized for a panel up to this width; wider panels are rejected
 * at port start. */
#define LVGL_PORT_MAX_WIDTH 800u

static uint16_t lvgl_draw_buf[LVGL_PORT_MAX_WIDTH * CONFIG_LVGL_DRAW_BUF_LINES] EAS_EXT_RAM;

/* ---------------- LVGL heap (external SRAM) -------------------------- */

/* Widgets, styles and draw contexts exhaust the kernel's CCM heap;
 * LVGL gets a private arena in the 1 MiB external FSMC SRAM
 * instead (.ext_ram, NOLOAD).  Single-threaded by construction:
 * every lv_malloc* call comes from the LVGL thread below, so the
 * lock-free eas_heap_* multi-instance API fits without a guard. */
static uint8_t lvgl_heap_arena[CONFIG_LVGL_HEAP_SIZE] EAS_EXT_RAM;
static struct eas_heap lvgl_heap;

/* ---------------- LVGL stdlib hooks (LV_STDLIB_CUSTOM) -------------- */

void *lv_malloc_core(size_t size)
{
	return eas_heap_malloc(&lvgl_heap, size);
}

void lv_free_core(void *p)
{
	eas_heap_free(&lvgl_heap, p);
}

void *lv_realloc_core(void *p, size_t new_size)
{
	return eas_heap_realloc(&lvgl_heap, p, new_size);
}

void lv_mem_monitor_core(lv_mem_monitor_t *mon)
{
	struct eas_heap_info info;

	eas_heap_info_get(&lvgl_heap, &info);
	mon->total_size = info.total;
	mon->free_size = info.free;
	mon->free_cnt = info.nfree;
	mon->used_cnt = info.nalloc;
	mon->max_used = info.max_used;
	mon->free_biggest_size = 0; /* not tracked by the two-level heap */
	mon->used_pct = info.total != 0u ? (uint8_t)(info.used * 100u / info.total) : 0u;
	mon->frag_pct = 0;
}

/* The private arena needs no bring-down/bring-up; the builtin pool
 * hooks are unused with LV_STDLIB_CUSTOM. */
void lv_mem_init(void)
{}

void lv_mem_deinit(void)
{}

/* ---------------- tick / delay callbacks ----------------------------- */

static uint32_t lvgl_tick_cb(void)
{
	return (uint32_t)eas_tick_get();
}

static void lvgl_delay_cb(uint32_t ms)
{
	eas_thread_sleep(ms);
}

/* ---------------- port state ----------------------------------------- */

struct lvgl_port {
	const struct device *display;
	const struct device *touch;
	lvgl_ui_fn ui;
	struct eas_thread *thread;

	/* Touch snapshot, written by the input listener (workqueue
	 * context) and read by the indev callback (LVGL thread). */
	volatile bool touch_down;
	volatile uint16_t touch_x;
	volatile uint16_t touch_y;
};

static struct lvgl_port port;

static void lvgl_touch_listener(const struct input_event *evt, void *user_data)
{
	struct lvgl_port *p = user_data;

	switch (evt->type) {
		case INPUT_EV_KEY:
			if (evt->code == INPUT_BTN_TOUCH)
				p->touch_down = evt->value != 0;
			break;
		case INPUT_EV_ABS:
			if (evt->code == INPUT_ABS_X)
				p->touch_x = (uint16_t)evt->value;
			else if (evt->code == INPUT_ABS_Y)
				p->touch_y = (uint16_t)evt->value;
			break;
		default:
			break;
	}
}

/* ---------------- display / indev glue ------------------------------- */

static void lvgl_flush_cb(lv_display_t *disp, const lv_area_t *area, uint8_t *px_map)
{
	struct lvgl_port *p = lv_display_get_user_data(disp);
	int rc = display_set_window(p->display, (uint16_t)area->x1, (uint16_t)area->y1,
				    (uint16_t)area->x2, (uint16_t)area->y2);

	if (rc == 0) {
		size_t count =
			(size_t)(area->x2 - area->x1 + 1) * (size_t)(area->y2 - area->y1 + 1);

		rc = display_write(p->display, (const uint16_t *)px_map, count);
	}
	if (rc != 0)
		EAS_LOG_WRN(lvgl, "flush (%d;%d)-(%d;%d) failed: %d", (int)area->x1, (int)area->y1,
			    (int)area->x2, (int)area->y2, rc);

	lv_display_flush_ready(disp);
}

static void lvgl_indev_read_cb(lv_indev_t *indev, lv_indev_data_t *data)
{
	struct lvgl_port *p = lv_indev_get_user_data(indev);

	(void)indev;
	data->state = p->touch_down ? LV_INDEV_STATE_PRESSED : LV_INDEV_STATE_RELEASED;
	data->point.x = p->touch_x;
	data->point.y = p->touch_y;
}

/* ---------------- run thread ----------------------------------------- */

static void lvgl_thread_entry(void *arg)
{
	struct lvgl_port *p = arg;

	eas_heap_init(&lvgl_heap);
	eas_heap_add_region(&lvgl_heap, lvgl_heap_arena, sizeof(lvgl_heap_arena));

	lv_init();
	lv_tick_set_cb(lvgl_tick_cb);
	lv_delay_set_cb(lvgl_delay_cb);

	struct display_info info;

	if (display_get_info(p->display, &info) != 0) {
		EAS_LOG_ERR(lvgl, "display get_info failed");
		return;
	}

	lv_display_t *disp = lv_display_create(info.width, info.height);

	lv_display_set_flush_cb(disp, lvgl_flush_cb);
	lv_display_set_user_data(disp, p);
	lv_display_set_buffers(disp, lvgl_draw_buf, NULL, sizeof(lvgl_draw_buf),
			       LV_DISPLAY_RENDER_MODE_PARTIAL);

	if (p->touch != NULL) {
		lv_indev_t *indev = lv_indev_create();

		lv_indev_set_type(indev, LV_INDEV_TYPE_POINTER);
		lv_indev_set_read_cb(indev, lvgl_indev_read_cb);
		lv_indev_set_user_data(indev, p);
		input_listener_register(lvgl_touch_listener, p);
		if (input_enable(p->touch) != 0)
			EAS_LOG_WRN(lvgl, "touch enable failed (display only)");
	}

	if (p->ui != NULL)
		p->ui();

	EAS_LOG_INF(lvgl, "running %ux%u", info.width, info.height);

	for (;;) {
		lv_timer_handler();
		eas_thread_sleep(CONFIG_LVGL_REFRESH_SLEEP_MS);
	}
}

/* ---------------- start ---------------------------------------------- */

int lvgl_port_start(const struct device *display, const struct device *touch, lvgl_ui_fn ui)
{
	if (display == NULL)
		return -EINVAL;
	if (port.thread != NULL)
		return -EALREADY;
	struct display_info info;

	if (display_get_info(display, &info) != 0)
		return -ENODEV;
	if (info.width > LVGL_PORT_MAX_WIDTH)
		return -EINVAL;

	port.display = display;
	port.touch = touch;
	port.ui = ui;
	void *stack = eas_malloc(CONFIG_LVGL_THREAD_STACK_SIZE);

	if (stack == NULL)
		return -ENOMEM;

	port.thread = eas_thread_create(NULL, "lvgl", CONFIG_LVGL_THREAD_PRIO, stack,
					CONFIG_LVGL_THREAD_STACK_SIZE, lvgl_thread_entry, &port);
	if (port.thread == NULL) {
		eas_free(stack);
		return -ENOMEM;
	}
	return 0;
}

bool lvgl_port_running(void)
{
	return port.thread != NULL;
}
