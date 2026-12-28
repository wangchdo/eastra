/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Weather fetch + JSON parse for the studio display
 *
 * The worker thread calls studio_weather_fetch() every 15 min;
 * it does one blocking HTTP GET to the discovered peer's weather
 * proxy (which fronts open-meteo.com over HTTPS) and extracts
 * the current conditions with simple key searches -- no JSON
 * parser, the response is a flat object with known field names.
 */

#include <stddef.h>
#include <stdlib.h>
#include <string.h>

#include <eas/log.h>
#include <eas/net/http.h>

#include "weather.h"

/* main.c owns the sample's log module. */
EAS_LOG_MODULE_DECLARE(studio);

struct studio_weather studio_weather;

/* Response buffer in the 1 MiB external SRAM: the JSON with all
 * its metadata fields is ~600 bytes, 2 KiB is comfortable. */
static char wx_buf[2048] __attribute__((section(".ext_ram"), aligned(4), used));

/* Find "key": followed by a number, return it as int × 10 (one
 * decimal digit).  Returns false when the key is absent. */
static bool json_num(const char *json, size_t len, const char *key, int *out)
{
	size_t klen = strlen(key);

	for (size_t i = 0; i + klen + 3u < len; i++) {
		if (json[i] != '"' || memcmp(json + i + 1, key, klen) != 0 ||
		    json[i + klen + 1] != '"')
			continue;
		size_t j = i + klen + 2;

		while (j < len && (json[j] == ' ' || json[j] == ':'))
			j++;
		int sign = 1;
		int whole = 0;
		int frac = 0;
		int frac_digits = 0;
		bool got_digit = false;

		if (j < len && json[j] == '-') {
			sign = -1;
			j++;
		}
		while (j < len && json[j] >= '0' && json[j] <= '9') {
			whole = whole * 10 + (json[j] - '0');
			got_digit = true;
			j++;
		}
		if (j < len && json[j] == '.') {
			j++;
			while (j < len && json[j] >= '0' && json[j] <= '9' && frac_digits < 1) {
				frac = json[j] - '0';
				frac_digits++;
				got_digit = true;
				j++;
			}
		}
		if (got_digit) {
			*out = sign * (whole * 10 + frac);
			return true;
		}
	}
	return false;
}

bool studio_weather_fetch(const char *peer_ip)
{
	struct eas_http_response r;
	char url[40];

	/* The peer (discovered at runtime, see main.c) fronts
	 * open-meteo.com over HTTPS; the board stack speaks plain
	 * HTTP only. */
	strcpy(url, "http://");
	strcat(url, peer_ip);
	strcat(url, ":8080/");
	if (eas_http_get(url, wx_buf, sizeof(wx_buf), &r) != 0)
		return false;
	if (r.status != 200 || r.body_len < 16)
		return false;

	int v;
	bool ok = false;

	if (json_num(r.body, r.body_len, "temperature_2m", &v)) {
		studio_weather.temp_c10 = v;
		ok = true;
	}
	if (json_num(r.body, r.body_len, "relative_humidity_2m", &v))
		studio_weather.humidity = v / 10; /* json_num ×10; humidity is an integer */
	if (json_num(r.body, r.body_len, "wind_speed_10m", &v))
		studio_weather.wind_k10 = v;
	if (json_num(r.body, r.body_len, "weather_code", &v))
		studio_weather.code = v / 10; /* json_num ×10; code is an integer */

	if (ok) {
		int t = studio_weather.temp_c10;

		studio_weather.valid = true;
		studio_weather.fails = 0;
		/* The log formatter has no "%%" escape (it echoes the
		 * percent sign twice): spell the unit out.  The sign
		 * leads the whole part: C's / and % truncate toward zero,
		 * so -2 printed "0.-2". */
		EAS_LOG_INF(studio, "weather %s%d.%d°C code=%d hum=%d percent wind=%d.%d km/h",
			    t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10, studio_weather.code,
			    studio_weather.humidity, studio_weather.wind_k10 / 10,
			    studio_weather.wind_k10 % 10);
	}
	return ok;
}

const char *studio_weather_desc(int code)
{
	if (code == 0)
		return "晴";
	if (code <= 2)
		return "多云";
	if (code == 3)
		return "阴";
	if (code <= 48)
		return "雾";
	if (code <= 57)
		return "毛毛雨";
	if (code <= 67)
		return "雨";
	if (code <= 77)
		return "雪";
	if (code <= 82)
		return "阵雨";
	if (code <= 99)
		return "雷雨";
	return "未知";
}
