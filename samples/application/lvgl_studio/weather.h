/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef STUDIO_WEATHER_H
#define STUDIO_WEATHER_H

#include <stdbool.h>
#include <stdint.h>

/** Weather snapshot, written by the worker, read by the LVGL timer. */
struct studio_weather {
	volatile int temp_c10; /**< °C × 10 (87 = 8.7 °C).       */
	volatile int humidity; /**< %.                              */
	volatile int wind_k10; /**< km/h × 10.                     */
	volatile int code;     /**< WMO weather code (0=clear...). */
	volatile bool valid;   /**< At least one successful fetch.          */
	/* Consecutive fetch failures since the data above was taken;
	 * bumped by the worker, cleared by studio_weather_fetch().
	 * The UI shows a stale placeholder once this grows, so old
	 * readings are never mistaken for current ones. */
	volatile unsigned int fails;
};

extern struct studio_weather studio_weather;

/**
 * @brief Fetch and parse one weather snapshot (blocking, ~2 s).
 *
 * GETs the peer's weather proxy over HTTP (the address comes from
 * the worker's peer discovery, see main.c), extracts the current
 * fields from the JSON, and updates studio_weather.
 *
 * @param peer_ip Dotted-quad address of the proxy host.
 *
 * @return true when the snapshot was updated.
 */
bool studio_weather_fetch(const char *peer_ip);

/** WMO weather code -> short Chinese description (UTF-8) for the
 * LCD; the glyphs live in wx_cn_16.c (Noto Sans SC subset). */
const char *studio_weather_desc(int code);
#endif
