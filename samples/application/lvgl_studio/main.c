/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief LVGL studio -- a rich touch application for the Explorer panel
 *
 * Four touch pages on the 800x480 panel (top buttons switch):
 *
 *   Dash      big software clock (no battery-backed RTC on this
 *             board, so the time starts at 12:00:00 and runs on
 *             the kernel tick until SNTP moves the anchor), a
 *             weather card fed by weather.c, and three arc gauges
 *             read live by the worker thread: the board
 *             potentiometer (PA5), free heap, and CPU load.
 *   Recorder  touch-controlled microphone recording through the
 *             ES8388 codec / I2S2ext capture path: tap REC to take
 *             up to 5 s (a live level meter rides the capture
 *             interrupts), PLAY echoes it out of the speaker, and
 *             a slider sets the codec's output volume.
 *   Controls  the two user LEDs behind switches, and a slider
 *             driving DAC1_OUT1 (PA4) from 0 to 3300 mV.
 *   Sensors   the QMA6100P accelerometer (three +-2 g bars), the
 *             ST480MC magnetometer as a compass ring, and DHT11
 *             temperature/humidity cards.
 *
 * Threading: the LVGL port runs its own thread; a "studio" worker
 * thread owns the slow/blocking hardware work (audio open/capture/
 * playback, ADC and sensor polling, the SNTP and weather
 * exchanges).  The two sides meet only through small volatile
 * fields -- UI events set request flags, the worker updates
 * progress/level, and a 100 ms lv_timer paints them.
 *
 * Diagnostics: the sample has no shell command, so everything it
 * reports -- display/touch/sensor bring-up, the discovered SNTP
 * peer, clock syncs, weather fetches, recording/playback failures --
 * is the system speaking on its own, and goes through the log
 * subsystem as the 'studio' module (CONFIG_SAMPLE_LVGL_STUDIO_LOG_LEVEL;
 * weather.c shares it through EAS_LOG_MODULE_DECLARE).
 */

#include <errno.h>
#include <math.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include <eas/app.h>
#include <eas/audio/audio.h>
#include <eas/clock.h>
#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/adc.h>
#include <eas/drivers/dac.h>
#include <eas/drivers/dht11.h>
#include <eas/drivers/gpio.h>
#include <eas/drivers/qma6100p.h>
#include <eas/drivers/st480mc.h>
#include <eas/heap.h>
#include <eas/kernel.h>
#include <eas/log.h>
#include <eas/mm.h>
#include <stdlib.h>
#include <eas/thread.h>

#include <generated/dt_devices.h>

#include "board.h"
#include "port.h"
#include "lvgl.h"

#include "font_file.h"
#include <eas/net/dhcp.h>
#include <eas/net/net.h>
#include <eas/net/net_if.h>
#include <eas/net/sntp.h>
#include "weather.h"
#include <eas/compiler.h>

EAS_LOG_MODULE_DEFINE(studio, CONFIG_SAMPLE_LVGL_STUDIO_LOG_LEVEL);

/* ---------------- palette ------------------------------------------ */

#define COL_BG      0x0d0f1a
#define COL_CARD    0x181c2c
#define COL_ACCENT  0x7fd4ff
#define COL_ACCENT2 0xffb86c
#define COL_OK      0x50fa7b
#define COL_REC     0xff5555
#define COL_TEXT    0xe8ecf4
#define COL_DIM     0x8a93a8

/* ---------------- hardware map (board facts) ----------------------- */

#define POT_ADC_CHANNEL 5u /* the RP1 potentiometer on ADC1_IN5 (PA5) */
#define DAC_OUT_CHANNEL 1u /* DAC1_OUT1 (PA4)                         */
#define DHT11_DATA_PIN  9u /* DHT11 data line on PG9                  */

/* ---------------- audio: touch-controlled recorder ------------------ */

#define REC_HZ         16000u /* capture rate                        */
#define BUF_FRAMES     512u   /* frames per DMA buffer               */
#define REC_MAX_SEC    5u     /* recording ceiling                   */
#define REC_MAX_FRAMES (REC_MAX_SEC * REC_HZ)
#define REC_LEVEL_MAX  8000 /* ISR peak mapped to a full VU bar    */

/* The DMA ping-pong buffers and the recording backing store live in
 * the external FSMC SRAM (.ext_ram): internal RAM's leftover is
 * precious and the kernel heap sits in the CCM. */
static int16_t dma_bufs[2][BUF_FRAMES * 2] EAS_EXT_RAM;
static int16_t rec_cap_bufs[2][BUF_FRAMES * 2] EAS_EXT_RAM;
static int16_t rec_store[REC_MAX_FRAMES] EAS_EXT_RAM;

static const struct audio_params rec_audio_params = {
	.rate = REC_HZ,
	.fmt = AUDIO_FMT_I2S,
	.width = AUDIO_WIDTH_16,
};

/* Written by the capture ISR, painted by the LVGL timer. */
static volatile unsigned int rec_frames; /* frames stored so far  */
static volatile unsigned int rec_level;  /* 0..100, per-buffer peak */
static volatile bool rec_stop_req;       /* UI asked to stop       */

/* UI -> worker request flags (one-shot, consumed by the worker). */
static volatile bool req_record;
static volatile bool req_play;

/* ---------------- onboard sensors (Sensors page) -------------------- */

static volatile int accel_mg[3];    /* QMA6100P X/Y/Z, milli-g */
static volatile int qma_ok;         /* chip detected           */
static volatile int temp_x10 = 250; /* DHT11 temperature x10   */
static volatile int hum_x10 = 400;  /* DHT11 humidity x10      */
static volatile bool dht_ok;
static volatile int mag_heading_x10; /* ST480MC heading, deg x10 */
static volatile bool mag_ok;

/** Fast atan2 approximation (max error ~0.07 deg) -- the kernel
 *  libc has no libm, and the compass display does not need exact
 *  arc-tangent precision. */
static float studio_atan2_deg(float y, float x)
{
	float abs_y = y < 0 ? -y : y;
	float angle;

	if (x == 0.0f && y == 0.0f)
		return 0.0f;

	if (x >= 0.0f) {
		float r = (x - abs_y) / (x + abs_y);

		angle = 45.0f - 45.0f * r;
	} else {
		float r = (x + abs_y) / (abs_y - x);

		angle = 135.0f - 45.0f * r;
	}

	return y < 0.0f ? -angle : angle;
}

/* Worker -> UI state (LVGL timer paints it). */
static volatile int studio_audio_state; /* enum audio_state */
static volatile unsigned int rec_len_frames;
static volatile bool ntp_synced;
static volatile int vol_pct = 75; /* UI -> worker: ES8388 output gain */

/* ---------------- peer address -------------------------------------- */

/* The direct-cable peer (PC or Pi) serves SNTP and the weather
 * proxy.  Primary source: the DHCP lease -- its server_id/gateway
 * is a live, validated peer by construction (it just served us).
 * Fallback when no DHCP server answers (net_config then applied
 * the static strings): the Kconfig-configured peer. */
static char peer_ip[16]; /* dotted quad, valid when peer_found */
static volatile bool peer_found;

/** Store @p ip (network byte order) as the peer, dotted.
 *
 * Hand-rolled formatter: pulling libc's snprintf drags newlib's
 * stdio/malloc/locale block into a RAM-full image.  The stored
 * (net_htonl) form sits in memory in wire order, so o[0]..o[3]
 * is already a.b.c.d. */
static void peer_set(uint32_t ip)
{
	char *p = peer_ip;
	const uint8_t *o = (const uint8_t *)&ip;
	char tmp[3];
	int n;

	for (int i = 0; i < 4; i++) {
		uint8_t v = o[i];

		n = 0;
		do {
			tmp[n++] = (char)('0' + v % 10u);
			v /= 10u;
		} while (v);
		while (n)
			*p++ = tmp[--n];
		if (i < 3)
			*p++ = '.';
	}
	*p = '\0';
	peer_found = true;
	EAS_LOG_INF(studio, "peer %s", peer_ip);
}

/** One discovery attempt (the worker retries on its cadence):
 * latch the DHCP lease's server/gateway, or -- once the interface
 * is up without a lease (net_config's static fallback) -- the
 * configured fallback peer.  Returns true when peer_found. */
static bool peer_discover(void)
{
	struct eas_dhcp_lease lease;

	if (eas_dhcp_last_lease(&lease)) {
		uint32_t ip = lease.server_id ? lease.server_id : lease.gw;

		if (ip == 0)
			return false;
		peer_set(ip);
		return true;
	}
	if (net_if_default != NULL && net_if_default->ip_addr != 0) {
		strcpy(peer_ip, CONFIG_SAMPLE_LVGL_STUDIO_SNTP_FALLBACK);
		peer_found = true;
		EAS_LOG_INF(studio, "peer %s (static fallback)", peer_ip);
	}
	return peer_found;
}

enum audio_state {
	AUDIO_IDLE = 0,
	AUDIO_RECORDING,
	AUDIO_PLAYING,
};

static unsigned int dma_cur; /* buffer index the ISR just finished */

/** Interrupt context: the playback DMA finished a buffer -- refill
 *  it from the recording, mono duplicated to L/R. */
static void rec_play_refill(const struct device *dev)
{
	(void)dev;
	static unsigned int pos;
	int16_t *b = dma_bufs[dma_cur];
	unsigned int len = rec_len_frames;

	for (unsigned int i = 0; i < BUF_FRAMES; i++) {
		int16_t s = rec_store[(pos + i) % len];

		b[2 * i] = s;
		b[2 * i + 1] = s;
	}
	pos = (pos + BUF_FRAMES) % len;
	dma_cur ^= 1u;
}

/** Interrupt context: the capture DMA completed a buffer -- append
 *  the mono take to the external-SRAM recording and publish the
 *  buffer peak as the VU level. */
static void rec_drain(const struct device *dev)
{
	(void)dev;
	static unsigned int stored;

	int16_t *dst = rec_store + stored;
	const int16_t *b = rec_cap_bufs[dma_cur];
	int peak = 0;

	for (unsigned int i = 0; i < BUF_FRAMES; i++) {
		int32_t s = b[2 * i];

		dst[i] = (int16_t)s;
		if (s < 0)
			s = -s;
		if (s > peak)
			peak = (int)s;
	}
	stored += BUF_FRAMES;
	if (stored > REC_MAX_FRAMES)
		stored = REC_MAX_FRAMES;
	rec_frames = stored;

	unsigned int lvl = (unsigned int)peak * 100u / REC_LEVEL_MAX;

	rec_level = lvl > 100u ? 100u : lvl;
	dma_cur ^= 1u;
}

static void rec_reset_store(void)
{
	rec_frames = 0;
	rec_level = 0;
	rec_stop_req = false;
	dma_cur = 0;
	memset(rec_cap_bufs, 0, sizeof(rec_cap_bufs));
}

/** Worker context: capture up to REC_MAX_SEC of mic audio, or until
 *  the UI asks to stop. */
static void do_record(void)
{
	rec_reset_store();
	studio_audio_state = AUDIO_RECORDING;

	if (audio_open(DT_SOUND, &rec_audio_params, AUDIO_DIR_CAPT) != 0) {
		EAS_LOG_ERR(studio, "capture open failed");
		studio_audio_state = AUDIO_IDLE;
		return;
	}
	if (audio_capture_start(DT_SOUND, rec_cap_bufs[0], rec_cap_bufs[1], BUF_FRAMES,
				rec_drain) != 0) {
		EAS_LOG_ERR(studio, "capture start failed");
		audio_close(DT_SOUND);
		studio_audio_state = AUDIO_IDLE;
		return;
	}

	/* Apply the current volume during recording too (the ALC
	 * output path is active). */
	audio_volume_set(DT_SOUND, (unsigned int)vol_pct, (unsigned int)vol_pct);

	while (!rec_stop_req && rec_frames < REC_MAX_FRAMES)
		eas_thread_sleep(20);

	audio_capture_stop(DT_SOUND);
	audio_close(DT_SOUND);
	rec_level = 0;
	studio_audio_state = AUDIO_IDLE;
	EAS_LOG_INF(studio, "recorded %u frames", (unsigned)rec_frames);
}

/** Worker context: play the recording back out of the speaker. */
static void do_play(void)
{
	unsigned int len = rec_len_frames;

	if (len == 0)
		return;
	studio_audio_state = AUDIO_PLAYING;

	if (audio_open(DT_SOUND, &rec_audio_params, AUDIO_DIR_PLAY) != 0) {
		EAS_LOG_ERR(studio, "play open failed");
		studio_audio_state = AUDIO_IDLE;
		return;
	}
	/* Apply the current volume after the card routing is up. */
	audio_volume_set(DT_SOUND, (unsigned int)vol_pct, (unsigned int)vol_pct);

	if (audio_play_start(DT_SOUND, dma_bufs[0], dma_bufs[1], BUF_FRAMES, rec_play_refill) !=
	    0) {
		EAS_LOG_ERR(studio, "play start failed");
		audio_close(DT_SOUND);
		studio_audio_state = AUDIO_IDLE;
		return;
	}

	unsigned int played = 0;

	while (played < len) {
		eas_thread_sleep(20);
		played += REC_HZ / 50u; /* 20 ms */

		/* Live volume: the worker is the only I2C user here,
		 * so no bus contention with the LVGL thread. */
		audio_volume_set(DT_SOUND, (unsigned int)vol_pct, (unsigned int)vol_pct);
	}

	audio_play_stop(DT_SOUND);
	audio_close(DT_SOUND);
	studio_audio_state = AUDIO_IDLE;
}

/* ---------------- software clock ------------------------------------ */

/* No battery-backed RTC on this board: the clock derives from the
 * kernel tick (crystal-driven, accurate).  A base epoch and the
 * tick at that moment anchor the display; an SNTP sync just moves
 * the base. */
static unsigned int clock_base_epoch = 12u * 3600u; /* 12:00:00 */
static unsigned int clock_base_tick;

static const char *cal_weekday_from(int y, int m, int d)
{
	static const char *const wd[] = {"Sun", "Mon", "Tue", "Wed", "Thu", "Fri", "Sat"};
	static const int t[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
	int w;

	if (m < 3)
		y -= 1;
	w = (y + y / 4 - y / 100 + y / 400 + t[m - 1] + d) % 7;
	return wd[w];
}

/** Anchor the clock at @p local (seconds since 1970, local time):
 *  the display derives from the hardware tick from here on. */
void studio_clock_set_from_epoch(unsigned int local)
{
	clock_base_epoch = local;
	clock_base_tick = (unsigned int)eas_tick_get();
}

/** Current local time (seconds since 1970) from the tick. */
static unsigned int clock_now(void)
{
	unsigned int elapsed =
		((unsigned int)eas_tick_get() - clock_base_tick) / CONFIG_TICKS_PER_SEC;

	return clock_base_epoch + elapsed;
}

/* ---------------- shared state -> LVGL timer ------------------------ */

static volatile unsigned int pot_mv;        /* worker samples the pot */
static volatile unsigned int heap_free_kb;  /* worker samples free heap */
static volatile unsigned int heap_free_pct; /* 0-100, free %          */

static void studio_worker(void *arg)
{
	(void)arg;

	bool dac_ready = false;
	unsigned int since_sync = 0;
	unsigned int since_wx = 0;
	unsigned int wx_period = 100;  /* first fetch 10 s after boot */
	unsigned int sync_period = 50; /* first try ~5 s after boot */
	unsigned int dht_tick = 0;

	/* Onboard sensors: the accelerometer and magnetometer hang on
	 * I2C1 (up since the EARLY level), the DHT11 data line is
	 * PG9. */
	if (qma6100p_init(DT_I2C1) == 0)
		qma_ok = true;
	else
		EAS_LOG_WRN(studio, "qma6100p not detected");
	if (st480mc_init(DT_I2C1) == 0)
		mag_ok = true;
	else
		EAS_LOG_WRN(studio, "st480mc not detected");
	dht11_init(DT_GPIOG, DHT11_DATA_PIN);

	for (;;) {
		if (req_record) {
			req_record = false;
			do_record();
		} else if (req_play) {
			req_play = false;
			do_play();
		} else {
			pot_mv = (unsigned int)adc_read_mv(DT_ADC1, POT_ADC_CHANNEL);
			struct eas_heap_info hi;

			if (eas_malloc_info(&hi) == 0) {
				heap_free_kb = (unsigned int)(hi.free / 1024u);
				heap_free_pct = hi.total > 0u
							? (unsigned int)(hi.free * 100u / hi.total)
							: 0u;
			}
		}
		if (!dac_ready) {
			/* The DAC parks at half scale until the slider
			 * moves; failure is not fatal (no such DAC on
			 * the board -> the Controls slider just shows
			 * the value). */
			if (dac_setup(DT_DAC1, DAC_OUT_CHANNEL, 12u) == 0)
				dac_ready = true;
		}

		/* Peer address: latch it once the DHCP lease (or the
		 * static fallback) is in; re-latch when an exchange
		 * fails (the peer may have re-addressed itself). */
		if (!peer_found)
			peer_discover();

		/* SNTP clock sync against the discovered peer: retry
		 * every 30 s until the first success, then hourly.  A
		 * query failure re-runs discovery -- the peer may have
		 * re-addressed itself. */
		if (peer_found && ++since_sync >= sync_period) {
			since_sync = 0;
			unsigned int utc;

			if (sntp_query(peer_ip, CONFIG_SAMPLE_LVGL_STUDIO_SNTP_PORT, &utc)) {
				int tz = CONFIG_SAMPLE_LVGL_STUDIO_SNTP_TZ_HOURS;

				studio_clock_set_from_epoch(utc + (unsigned int)tz * 3600u);
				ntp_synced = true;
				sync_period = 36000; /* 1 h at 100 ms steps */
				EAS_LOG_INF(studio, "clock synced via SNTP");
				/* Network round-trips proven: pull the first
				 * weather now instead of waiting out the
				 * fixed 10 s timer. */
				if (!studio_weather.valid)
					since_wx = wx_period;
			} else {
				sync_period = 300; /* retry in 30 s */
				EAS_LOG_WRN(studio, "sntp query failed");
				peer_found = false; /* re-latch on the next pass */
			}
		}

		/* Weather fetch from the discovered peer: right after
		 * the first SNTP sync (or 10 s after boot as the
		 * fallback), then every 15 min.  The HTTP exchange
		 * takes ~2 s (TCP + response); the worker blocks
		 * here, which the LVGL timer is fine with (it runs on
		 * its own thread).  Early misses retry fast;
		 * persistent failures back off to a minute. */
		if (peer_found && ++since_wx >= wx_period) {
			static unsigned int wx_fails;

			since_wx = 0;
			eas_tick_t wx_t0 = eas_tick_get();

			if (studio_weather_fetch(peer_ip)) {
				wx_period = 9000; /* 15 min at 100 ms */
				wx_fails = 0;
				EAS_LOG_INF(studio, "weather in %u ms",
					    (unsigned)EAS_TICKS_TO_MS(eas_tick_get() - wx_t0));
			} else {
				studio_weather.fails++;
				EAS_LOG_WRN(studio, "weather fetch failed after %u ms",
					    (unsigned)EAS_TICKS_TO_MS(eas_tick_get() - wx_t0));
				wx_period = ++wx_fails <= 3u ? 100u : 600u;
				if (wx_fails > 3u) { /* peer moved? */
					peer_found = false;
					wx_fails = 0;
				}
			}
		}

		/* Onboard sensor polling: accelerometer and magnetometer
		 * every 200 ms (soft-I2C bit-banging is CPU-expensive),
		 * DHT11 once per 4 s. */
		if (qma_ok && (dht_tick & 1u) == 0u) {
			float g[3];

			if (qma6100p_read_g(DT_I2C1, g) == 0) {
				accel_mg[0] = (int)(g[0] * 1000.0f);
				accel_mg[1] = (int)(g[1] * 1000.0f);
				accel_mg[2] = (int)(g[2] * 1000.0f);
			}
		}
		if (mag_ok && (dht_tick & 1u) == 1u) {
			int mx, my, mz;

			if (st480mc_read_gauss(DT_I2C1, &mx, &my, &mz) == 0) {
				float heading = studio_atan2_deg((float)my, (float)mx);

				if (heading < 0)
					heading += 360.0f;
				mag_heading_x10 = (int)(heading * 10.0f);
			}
		}
		if (++dht_tick >= 40u) { /* 4 s */
			dht_tick = 0;
			uint16_t hum, temp;

			if (dht11_read(&hum, &temp) == 0) {
				hum_x10 = (int)hum;
				temp_x10 = (int)temp;
				dht_ok = true;
			} else {
				dht_ok = false;
			}
		}
		eas_thread_sleep(100);
	}
}

/* ---------------- UI ------------------------------------------------ */

static lv_obj_t *nav_buttons[4];
static lv_obj_t *pages[4];

static lv_obj_t *time_label;
static lv_obj_t *date_label;
static lv_obj_t *uptime_label;
static lv_obj_t *sync_label;
static lv_obj_t *weather_label;
static lv_obj_t *weather_detail_label;

/* 24 px Noto Sans SC subset (ASCII + the weather-description glyphs),
 * generated with lv_font_conv; renders the UTF-8 strings from
 * studio_weather_desc(). */
LV_FONT_DECLARE(wx_cn_24);

/* Full-CJK 16 px font from the SD card (font_file.c port), or NULL
 * when the card/bin is absent -- labels then fall back to the
 * built-in subset above. */
static const lv_font_t *cn_font;

static lv_obj_t *pot_ring;
static lv_obj_t *pot_label;
static lv_obj_t *heap_ring;
static lv_obj_t *heap_label;
static lv_obj_t *load_ring;
static lv_obj_t *load_label;

static void studio_timer_cb(lv_timer_t *t);

static lv_obj_t *rec_button;
static lv_obj_t *rec_button_label;
static lv_obj_t *rec_status_label;
static lv_obj_t *rec_time_label;
static lv_obj_t *rec_level_bar;
static lv_obj_t *rec_play_button;

static lv_obj_t *accel_bars[3];
static lv_obj_t *accel_labels[3];
static lv_obj_t *temp_label;
static lv_obj_t *hum_label;
static lv_obj_t *compass_ring;
static lv_obj_t *compass_label;

static lv_obj_t *dac_label;
static lv_obj_t *vol_label;

static lv_obj_t *make_card(lv_obj_t *parent, int x, int y, int w, int h)
{
	lv_obj_t *card = lv_obj_create(parent);

	lv_obj_set_pos(card, x, y);
	lv_obj_set_size(card, w, h);
	lv_obj_set_style_bg_color(card, lv_color_hex(COL_CARD), 0);
	lv_obj_set_style_bg_opa(card, LV_OPA_COVER, 0);
	lv_obj_set_style_radius(card, 12, 0);
	lv_obj_set_style_border_width(card, 1, 0);
	lv_obj_set_style_border_color(card, lv_color_hex(0x2a3050), 0);
	lv_obj_set_style_pad_all(card, 10, 0);
	return card;
}

static void page_show(unsigned int idx)
{
	for (unsigned int i = 0; i < 4u; i++) {
		if (i == idx)
			lv_obj_set_hidden(pages[i], false);
		else
			lv_obj_set_hidden(pages[i], true);

		lv_obj_set_style_bg_color(
			nav_buttons[i],
			i == idx ? lv_color_hex(COL_ACCENT) : lv_color_hex(COL_CARD), 0);
		lv_obj_set_style_text_color(
			nav_buttons[i], i == idx ? lv_color_hex(COL_BG) : lv_color_hex(COL_TEXT),
			0);
	}
}

static void nav_event_cb(lv_event_t *e)
{
	lv_obj_t *btn = lv_event_get_target(e);

	page_show((unsigned int)(uintptr_t)lv_event_get_user_data(e));
	(void)btn;
}

static void rec_button_event_cb(lv_event_t *e)
{
	(void)e;

	if (studio_audio_state == AUDIO_IDLE) {
		/* A new take always starts from a clean slate: the
		 * old length must not leak into the new recording's
		 * playback. */
		rec_reset_store();
		rec_len_frames = 0;
		req_record = true;
	} else if (studio_audio_state == AUDIO_RECORDING) {
		rec_stop_req = true;
	}
}

static void play_button_event_cb(lv_event_t *e)
{
	(void)e;

	if (studio_audio_state == AUDIO_IDLE && rec_len_frames > 0)
		req_play = true;
}

static void led_switch_event_cb(lv_event_t *e)
{
	bool on = lv_obj_has_state(lv_event_get_target(e), LV_STATE_CHECKED);
	uint32_t idx = (uint32_t)(uintptr_t)lv_event_get_user_data(e);

	/* Explorer LEDs are active low. */
	gpio_set(BOARD_LED_GPIO_DEV, idx == 0u ? BOARD_LED_0_PIN : BOARD_LED_1_PIN, !on);
}

static void dac_slider_event_cb(lv_event_t *e)
{
	lv_obj_t *slider = lv_event_get_target(e);
	int mv = lv_slider_get_value(slider) * 33; /* 0..100 -> 0..3300 */

	if (dac_write_mv(DT_DAC1, DAC_OUT_CHANNEL, mv) == 0)
		lv_label_set_text_fmt(dac_label, "DAC1_OUT1: %d mV", mv);
}

static void vol_slider_event_cb(lv_event_t *e)
{
	lv_obj_t *slider = lv_event_get_target(e);

	vol_pct = lv_slider_get_value(slider);
	lv_label_set_text_fmt(vol_label, "vol %d%%", vol_pct);
}

static void build_header(lv_obj_t *parent)
{
	lv_obj_t *title = lv_label_create(parent);

	lv_label_set_text(title, "eastra  STUDIO");
	lv_obj_set_style_text_font(title, &lv_font_montserrat_24, 0);
	lv_obj_set_style_text_color(title, lv_color_hex(COL_ACCENT), 0);
	lv_obj_align(title, LV_ALIGN_TOP_LEFT, 20, 14);

	date_label = lv_label_create(parent);
	lv_obj_set_style_text_color(date_label, lv_color_hex(COL_TEXT), 0);
	lv_obj_align(date_label, LV_ALIGN_TOP_RIGHT, -20, 8);

	uptime_label = lv_label_create(parent);
	lv_label_set_text(uptime_label, "up 0 s");
	lv_obj_set_style_text_color(uptime_label, lv_color_hex(COL_DIM), 0);
	lv_obj_align(uptime_label, LV_ALIGN_TOP_RIGHT, -20, 30);

	sync_label = lv_label_create(parent);
	lv_label_set_text(sync_label, "NTP: waiting for first sync");
	lv_obj_set_style_text_color(sync_label, lv_color_hex(COL_DIM), 0);
	lv_obj_align(sync_label, LV_ALIGN_TOP_RIGHT, -20, 48);
}

static void build_nav(lv_obj_t *parent)
{
	static const char *const names[4] = {"Dash", "Recorder", "Controls", "Sensors"};

	for (unsigned int i = 0; i < 4u; i++) {
		nav_buttons[i] = lv_button_create(parent);
		lv_obj_set_size(nav_buttons[i], 140, 38);
		lv_obj_align(nav_buttons[i], LV_ALIGN_TOP_MID, (int)i * 190 - 285, 62);
		lv_obj_set_style_radius(nav_buttons[i], 19, 0);
		lv_obj_add_event_cb(nav_buttons[i], nav_event_cb, LV_EVENT_CLICKED,
				    (void *)(uintptr_t)i);
		lv_label_create(nav_buttons[i]);
		lv_obj_t *lbl = lv_obj_get_child(nav_buttons[i], 0);

		lv_label_set_text(lbl, names[i]);
	}
}

static lv_obj_t *make_ring(lv_obj_t *parent, int x, int y, int size, lv_color_t color)
{
	lv_obj_t *ring = lv_arc_create(parent);

	lv_arc_set_rotation(ring, 135);
	lv_arc_set_bg_angles(ring, 0, 270);
	lv_arc_set_range(ring, 0, 100);
	lv_arc_set_value(ring, 0);
	lv_obj_set_size(ring, size, size);
	lv_obj_set_pos(ring, x, y);
	lv_obj_remove_style(ring, NULL, LV_PART_KNOB);
	lv_obj_set_clickable(ring, false);
	lv_obj_set_style_arc_width(ring, 14, LV_PART_INDICATOR);
	lv_obj_set_style_arc_width(ring, 14, LV_PART_MAIN);
	lv_obj_set_style_arc_color(ring, lv_color_hex(0x232840), LV_PART_MAIN);
	lv_obj_set_style_arc_color(ring, color, LV_PART_INDICATOR);
	return ring;
}

static lv_obj_t *make_ring_label(lv_obj_t *ring, const char *text, lv_color_t color)
{
	lv_obj_t *lbl = lv_label_create(ring);

	lv_label_set_text_fmt(lbl, "%s\n%s", text, "0%");
	lv_obj_set_style_text_align(lbl, LV_TEXT_ALIGN_CENTER, 0);
	lv_obj_set_style_text_color(lbl, color, 0);
	lv_obj_center(lbl);
	return lbl;
}

static void build_dash_page(lv_obj_t *page)
{
	/* Clock: large, left-of-center. */
	time_label = lv_label_create(page);
	lv_label_set_text(time_label, "12:00:00");
	lv_obj_set_style_text_font(time_label, &lv_font_montserrat_48, 0);
	lv_obj_set_style_text_color(time_label, lv_color_hex(COL_TEXT), 0);
	lv_obj_align(time_label, LV_ALIGN_TOP_LEFT, 40, 10);

	/* Weather: big temperature right-of-center, details below. */
	weather_label = lv_label_create(page);
	lv_label_set_text(weather_label, "--"
					 "\xC2\xB0"
					 "C");
	lv_obj_set_style_text_font(weather_label, &lv_font_montserrat_48, 0);
	lv_obj_set_style_text_color(weather_label, lv_color_hex(COL_ACCENT), 0);
	lv_obj_align(weather_label, LV_ALIGN_TOP_RIGHT, -40, 10);

	weather_detail_label = lv_label_create(page);
	lv_label_set_text(weather_detail_label, "waiting...");
	/* Subset at build time; studio_ui() upgrades to the SD card's
	 * full library once it finishes loading. */
	lv_obj_set_style_text_font(weather_detail_label, &wx_cn_24, 0);
	lv_obj_set_style_text_color(weather_detail_label, lv_color_hex(COL_DIM), 0);
	lv_obj_align(weather_detail_label, LV_ALIGN_TOP_RIGHT, -40, 70);

	/* Ring gauges: three across the bottom. */
	pot_ring = make_ring(page, 55, 140, 150, lv_color_hex(COL_OK));
	pot_label = make_ring_label(pot_ring, "POT", lv_color_hex(COL_OK));

	heap_ring = make_ring(page, 325, 140, 150, lv_color_hex(0x9d7fff));
	lv_arc_set_range(heap_ring, 0, 100);
	heap_label = make_ring_label(heap_ring, "HEAP", lv_color_hex(0x9d7fff));

	load_ring = make_ring(page, 595, 140, 150, lv_color_hex(COL_ACCENT2));
	load_label = make_ring_label(load_ring, "LOAD", lv_color_hex(COL_ACCENT2));
}

static void build_recorder_page(lv_obj_t *page)
{
	rec_button = lv_button_create(page);
	lv_obj_set_size(rec_button, 130, 130);
	lv_obj_set_pos(rec_button, 60, 60);
	lv_obj_set_style_radius(rec_button, LV_RADIUS_CIRCLE, 0);
	lv_obj_set_style_bg_color(rec_button, lv_color_hex(COL_REC), 0);
	lv_obj_add_event_cb(rec_button, rec_button_event_cb, LV_EVENT_CLICKED, NULL);
	rec_button_label = lv_label_create(rec_button);
	lv_label_set_text(rec_button_label, "REC");
	lv_obj_set_style_text_font(rec_button_label, &lv_font_montserrat_24, 0);
	lv_obj_set_style_text_color(rec_button_label, lv_color_hex(0xffffff), 0);
	lv_obj_center(rec_button_label);

	rec_level_bar = lv_bar_create(page);
	lv_obj_set_size(rec_level_bar, 34, 190);
	lv_obj_set_pos(rec_level_bar, 240, 30);
	lv_bar_set_range(rec_level_bar, 0, 100);
	lv_bar_set_value(rec_level_bar, 0, LV_ANIM_OFF);

	rec_status_label = lv_label_create(page);
	lv_label_set_text(rec_status_label, "idle -- tap REC to record 5 s");
	lv_obj_set_style_text_color(rec_status_label, lv_color_hex(COL_TEXT), 0);
	lv_obj_set_pos(rec_status_label, 300, 40);

	rec_time_label = lv_label_create(page);
	lv_label_set_text(rec_time_label, "0.0 / 5.0 s");
	lv_obj_set_style_text_font(rec_time_label, &lv_font_montserrat_24, 0);
	lv_obj_set_style_text_color(rec_time_label, lv_color_hex(COL_ACCENT), 0);
	lv_obj_set_pos(rec_time_label, 300, 80);

	rec_play_button = lv_button_create(page);
	lv_obj_set_size(rec_play_button, 130, 46);
	lv_obj_set_pos(rec_play_button, 300, 130);
	lv_obj_add_state(rec_play_button, LV_STATE_DISABLED);
	lv_obj_add_event_cb(rec_play_button, play_button_event_cb, LV_EVENT_CLICKED, NULL);
	lv_label_create(rec_play_button);
	lv_obj_t *play_label = lv_obj_get_child(rec_play_button, 0);

	lv_label_set_text(play_label, "PLAY");
	lv_obj_center(play_label);

	/* Volume slider: adjust the ES8388 output gain while
	 * playing back. */
	vol_label = lv_label_create(page);
	lv_label_set_text(vol_label, "vol 75%");
	lv_obj_set_style_text_color(vol_label, lv_color_hex(COL_ACCENT), 0);
	lv_obj_set_pos(vol_label, 300, 188);

	lv_obj_t *vol = lv_slider_create(page);
	lv_obj_set_size(vol, 200, 14);
	lv_obj_set_pos(vol, 300, 215);
	lv_obj_set_ext_click_area(vol, 15);
	lv_slider_set_value(vol, 75, LV_ANIM_OFF);
	lv_obj_add_event_cb(vol, vol_slider_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
}

static void build_controls_page(lv_obj_t *page)
{
	static const char *const names[2] = {"LED0 (PF9)", "LED1 (PF10)"};

	for (unsigned int i = 0; i < 2u; i++) {
		lv_obj_t *card = make_card(page, 20 + i * 380, 10, 360, 110);
		lv_obj_t *lbl = lv_label_create(card);
		lv_obj_t *sw = lv_switch_create(card);

		lv_label_set_text(lbl, names[i]);
		lv_obj_set_style_text_color(lbl, lv_color_hex(COL_TEXT), 0);
		lv_obj_align(lbl, LV_ALIGN_TOP_LEFT, 8, 6);
		lv_obj_set_size(sw, 70, 36);
		lv_obj_align(sw, LV_ALIGN_BOTTOM_RIGHT, -10, -8);
		lv_obj_add_event_cb(sw, led_switch_event_cb, LV_EVENT_VALUE_CHANGED,
				    (void *)(uintptr_t)i);
	}

	lv_obj_t *card = make_card(page, 20, 130, 740, 130);
	lv_obj_t *title = lv_label_create(card);

	lv_label_set_text(title, "DAC1_OUT1 (PA4)");
	lv_obj_set_style_text_color(title, lv_color_hex(COL_TEXT), 0);
	lv_obj_align(title, LV_ALIGN_TOP_LEFT, 8, 6);

	lv_obj_t *slider = lv_slider_create(card);
	lv_obj_set_width(slider, 560);
	lv_obj_align(slider, LV_ALIGN_LEFT_MID, 10, 10);
	lv_obj_set_ext_click_area(slider, 12);
	dac_label = lv_label_create(card);
	lv_label_set_text(dac_label, "DAC1_OUT1: 1650 mV");
	lv_obj_set_style_text_color(dac_label, lv_color_hex(COL_ACCENT2), 0);
	lv_obj_align(dac_label, LV_ALIGN_BOTTOM_RIGHT, -12, -8);
	lv_slider_set_value(slider, 50, LV_ANIM_OFF);
	lv_obj_add_event_cb(slider, dac_slider_event_cb, LV_EVENT_VALUE_CHANGED, NULL);
}
static void build_sensors_page(lv_obj_t *page)
{
	/* Compass: heading ring driven by the ST480MC magnetometer. */
	compass_ring = make_ring(page, 20, 10, 170, lv_color_hex(COL_REC));
	compass_label = make_ring_label(compass_ring, "HDG", lv_color_hex(COL_REC));

	/* Accelerometer: three horizontal bars, +-2 g each. */
	static const char *const axes[3] = {"X", "Y", "Z"};
	static const uint32_t colors[3] = {COL_OK, COL_ACCENT2, COL_ACCENT};

	for (unsigned int i = 0; i < 3u; i++) {
		lv_obj_t *card = make_card(page, 20, 10 + i * 108, 360, 96);
		char buf[8];

		buf[0] = axes[i][0];
		buf[1] = '\0';

		accel_labels[i] = lv_label_create(card);
		lv_label_set_text_fmt(accel_labels[i], "%s  +0.00 g", axes[i]);
		lv_obj_set_style_text_color(accel_labels[i], lv_color_hex(colors[i]), 0);
		lv_obj_align(accel_labels[i], LV_ALIGN_TOP_LEFT, 8, 4);

		accel_bars[i] = lv_bar_create(card);
		lv_obj_set_size(accel_bars[i], 320, 18);
		lv_obj_align(accel_bars[i], LV_ALIGN_BOTTOM_LEFT, 8, -6);
		lv_bar_set_range(accel_bars[i], -2000, 2000); /* +-2 g, mg */
		lv_bar_set_value(accel_bars[i], 0, LV_ANIM_OFF);
		(void)buf;
	}

	/* DHT11: temperature and humidity cards. */
	lv_obj_t *tcard = make_card(page, 400, 10, 340, 108);

	temp_label = lv_label_create(tcard);
	lv_label_set_text(temp_label, "temp: --.- C");
	lv_obj_set_style_text_font(temp_label, &lv_font_montserrat_24, 0);
	lv_obj_set_style_text_color(temp_label, lv_color_hex(COL_ACCENT2), 0);
	lv_obj_center(temp_label);

	lv_obj_t *hcard = make_card(page, 400, 130, 340, 108);

	hum_label = lv_label_create(hcard);
	lv_label_set_text(hum_label, "humidity: --.- %");
	lv_obj_set_style_text_font(hum_label, &lv_font_montserrat_24, 0);
	lv_obj_set_style_text_color(hum_label, lv_color_hex(COL_ACCENT), 0);
	lv_obj_center(hum_label);
}

static void studio_ui(void)
{
	lv_obj_t *scr = lv_screen_active();

	lv_obj_set_style_bg_color(scr, lv_color_hex(COL_BG), 0);
	lv_obj_set_style_bg_opa(scr, LV_OPA_COVER, 0);
	lv_obj_set_scrollable(scr, false);

	build_header(scr);
	build_nav(scr);

	pages[0] = lv_obj_create(scr);
	pages[1] = lv_obj_create(scr);
	pages[2] = lv_obj_create(scr);
	pages[3] = lv_obj_create(scr);
	for (unsigned int i = 0; i < 4u; i++) {
		lv_obj_set_pos(pages[i], 20, 110);
		lv_obj_set_size(pages[i], 760, 350);
		lv_obj_set_style_bg_opa(pages[i], LV_OPA_TRANSP, 0);
		lv_obj_set_style_border_width(pages[i], 0, 0);
		lv_obj_set_scrollable(pages[i], false);
		lv_obj_set_style_pad_all(pages[i], 0, 0);
	}

	build_dash_page(pages[0]);
	build_recorder_page(pages[1]);
	build_controls_page(pages[2]);
	build_sensors_page(pages[3]);
	page_show(0);

	lv_timer_create(studio_timer_cb, 100, NULL);

	/* Paint before blocking: the port's refresh loop only runs
	 * once studio_ui returns, so without this forced flush the
	 * screen stays dark through the whole font load below. */
	lv_refr_now(NULL);

	/* Full-CJK font from the SD card, loaded after the UI is up:
	 * the eager metadata scan walks the whole glyph table (the
	 * upstream bit-iterator's cache window jumps over bitmaps) and
	 * monopolizes this thread for the scan's duration, so labels
	 * start on the built-in subset and upgrade in place when the
	 * library lands.  Runs on the LVGL thread: the port's
	 * allocator is single-threaded. */
	cn_font = eas_lvgl_font_load_fatfs("cn24.bin");
	if (cn_font != NULL)
		lv_obj_set_style_text_font(weather_detail_label, cn_font, 0);
}

/* ---------------- 100 ms paint timer -------------------------------- */

static void studio_timer_cb(lv_timer_t *t)
{
	(void)t;
	static unsigned int level_disp;
	static unsigned int tick500;

	/* --- clock: derived from the hardware tick (crystal-accurate);
	 * --- refreshed at a 500 ms cadence --- */
	if (++tick500 % 5u == 0u) {
		unsigned int now = clock_now();
		unsigned int days = now / 86400u;
		unsigned int secs = now % 86400u;
		int hh = (int)(secs / 3600u);
		int mm = (int)((secs / 60u) % 60u);
		int ss = (int)(secs % 60u);

		/* civil-from-days (Howard Hinnant) */
		unsigned int z = days + 719468u;
		unsigned int era = z / 146097u;
		unsigned int doe = z - era * 146097u;
		unsigned int yoe = (doe - doe / 1460u + doe / 36524u - doe / 146096u) / 365u;
		int yy = (int)yoe + (int)era * 400;
		unsigned int doy = doe - (365u * yoe + yoe / 4u - yoe / 100u);
		unsigned int mp = (5u * doy + 2u) / 153u;
		unsigned int dd = doy - (153u * mp + 2u) / 5u + 1u;
		unsigned int mo = mp < 10u ? mp + 3u : mp - 9u;

		yy += mo <= 2u ? 1 : 0;

		lv_label_set_text_fmt(time_label, "%02d:%02d:%02d", hh, mm, ss);
		lv_label_set_text_fmt(date_label, "%04d-%02d-%02d  %s", yy, mo, dd,
				      cal_weekday_from(yy, (int)mo, (int)dd));
		lv_label_set_text_fmt(uptime_label, "up %u s",
				      (unsigned)(eas_tick_get() / CONFIG_TICKS_PER_SEC));
		if (ntp_synced) {
			lv_label_set_text_fmt(sync_label, "NTP synced from %s", peer_ip);
		} else if (peer_found) {
			lv_label_set_text_fmt(sync_label, "NTP: querying %s", peer_ip);
		} else {
			lv_label_set_text(sync_label, "NTP: discovering peer");
		}

		/* Weather card (written by the worker, read here).
		 * After repeated fetch failures the snapshot is stale:
		 * show a placeholder instead of old numbers that read
		 * as current.  Two strikes absorbs a transient miss. */
		if (studio_weather.valid) {
			static int last_wx_temp = -999;
			static bool last_wx_stale;
			bool wx_stale = studio_weather.fails >= 2u;

			if (wx_stale != last_wx_stale) {
				last_wx_stale = wx_stale;
				last_wx_temp = -999; /* re-render on mode switch */
			}
			if (wx_stale) {
				if (last_wx_temp != -1) {
					last_wx_temp = -1;
					lv_label_set_text(weather_label, "--.-"
									 "\xC2\xB0"
									 "C");
					lv_label_set_text(weather_detail_label, "update failed");
				}
			} else if (studio_weather.temp_c10 != last_wx_temp) {
				int t = studio_weather.temp_c10;

				last_wx_temp = t;
				/* The sign leads the whole part: C's / and %
				 * truncate toward zero, so -2 printed "0.-2". */
				lv_label_set_text_fmt(weather_label,
						      "%s%d.%d"
						      "\xC2\xB0"
						      "C",
						      t < 0 ? "-" : "", abs(t) / 10, abs(t) % 10);
				lv_label_set_text_fmt(weather_detail_label, "%s  %d%%  %d km/h",
						      studio_weather_desc(studio_weather.code),
						      studio_weather.humidity,
						      studio_weather.wind_k10 / 10);
			}
		}
	}

	/* --- dashboard gauges: only touch widgets whose value changed --- */
	static int last_pot_pct = -1;
	static int last_load_pct = -1;
	static int last_heap_pct = -1;
	int pct = (int)(pot_mv * 100u / 3300u);
	int load = (int)eas_cpu_load_pct();
	int hfree = (int)heap_free_pct;

	if (pct != last_pot_pct) {
		lv_arc_set_value(pot_ring, pct);
		lv_label_set_text_fmt(pot_label, "POT\n%u%%", (unsigned int)pct);
		last_pot_pct = pct;
	}
	if (load != last_load_pct) {
		lv_arc_set_value(load_ring, load);
		lv_label_set_text_fmt(load_label, "LOAD\n%u%%", (unsigned int)load);
		last_load_pct = load;
	}
	if (hfree != last_heap_pct) {
		lv_arc_set_value(heap_ring, hfree);
		lv_label_set_text_fmt(heap_label, "HEAP\n%u KB", heap_free_kb);
		last_heap_pct = hfree;
	}

	/* --- sensors page: only touch widgets whose value changed --- */
	static const uint32_t accel_colors[3] = {COL_OK, COL_ACCENT2, COL_ACCENT};
	static int last_accel_mg[3];
	static int last_temp_x10 = -1;
	static int last_hum_x10 = -1;
	static int last_heading = -1;

	for (unsigned int i = 0; i < 3u; i++) {
		int mg = accel_mg[i];

		if (mg == last_accel_mg[i])
			continue;
		lv_bar_set_value(accel_bars[i], mg, LV_ANIM_OFF);
		lv_label_set_text_fmt(accel_labels[i], "%s  %s%d.%02d g",
				      i == 0u   ? "X"
				      : i == 1u ? "Y"
						: "Z",
				      mg < 0 ? "-" : "+", abs(mg) / 1000, (abs(mg) % 1000) / 10);
		lv_obj_set_style_text_color(accel_labels[i], lv_color_hex(accel_colors[i]), 0);
		last_accel_mg[i] = mg;
	}

	if (dht_ok && (temp_x10 != last_temp_x10 || hum_x10 != last_hum_x10)) {
		if (temp_x10 != last_temp_x10) {
			lv_label_set_text_fmt(temp_label, "temp: %d.%d C", temp_x10 / 10,
					      temp_x10 % 10);
			last_temp_x10 = temp_x10;
		}
		if (hum_x10 != last_hum_x10) {
			lv_label_set_text_fmt(hum_label, "humidity: %d.%d %%", hum_x10 / 10,
					      hum_x10 % 10);
			last_hum_x10 = hum_x10;
		}
	} else if (!dht_ok && last_temp_x10 != -1) {
		lv_label_set_text(temp_label, "temp: --.- C");
		lv_label_set_text(hum_label, "humidity: --.- %");
		last_temp_x10 = -1;
	}

	if (mag_ok) {
		int hdg = mag_heading_x10 / 10;

		if (hdg != last_heading) {
			lv_arc_set_value(compass_ring, hdg % 360);
			lv_label_set_text_fmt(compass_label, "HDG\n%d°", hdg);
			last_heading = hdg;
		}
	}

	/* --- compass (ST480MC magnetometer) --- */
	if (mag_ok) {
		int hdg = mag_heading_x10 / 10;

		lv_arc_set_value(compass_ring, hdg % 360);
		lv_label_set_text_fmt(compass_label, "HDG\n%d°", hdg);
	} else {
		lv_obj_set_style_arc_opa(compass_ring, LV_OPA_30, LV_PART_INDICATOR);
		lv_label_set_text_fmt(compass_label, "HDG\n--");
	}

	/* --- recorder --- */
	if (studio_audio_state == AUDIO_RECORDING) {
		level_disp = rec_level > level_disp ? rec_level : level_disp * 8u / 10u;
		lv_bar_set_value(rec_level_bar, (int32_t)level_disp, LV_ANIM_OFF);
		lv_label_set_text_fmt(rec_time_label, "%u.%u / %u.0 s", rec_frames / REC_HZ,
				      rec_frames % REC_HZ * 10u / REC_HZ, REC_MAX_SEC);
		lv_label_set_text(rec_status_label, "recording -- tap the red button to stop");
		if (rec_frames >= REC_MAX_FRAMES)
			rec_len_frames = rec_frames;
	} else if (studio_audio_state == AUDIO_PLAYING) {
		lv_label_set_text(rec_status_label, "playing back...");
		level_disp = level_disp * 8u / 10u;
		lv_bar_set_value(rec_level_bar, (int32_t)level_disp, LV_ANIM_OFF);
	} else {
		level_disp = rec_level;
		if (rec_frames > 0)
			rec_len_frames = rec_frames;
		lv_label_set_text(rec_status_label, rec_len_frames > 0
							    ? "recorded -- PLAY to hear it"
							    : "idle -- tap REC to record 5 s");
		lv_bar_set_value(rec_level_bar, 0, LV_ANIM_OFF);
	}

	if (studio_audio_state == AUDIO_RECORDING) {
		lv_obj_set_style_bg_color(rec_button, lv_color_hex(0x7a2020), 0);
		lv_label_set_text(rec_button_label, "STOP");
		lv_obj_add_state(rec_play_button, LV_STATE_DISABLED);
	} else {
		lv_obj_set_style_bg_color(rec_button, lv_color_hex(COL_REC), 0);
		lv_label_set_text(rec_button_label, "REC");
		if (rec_len_frames > 0)
			lv_obj_remove_state(rec_play_button, LV_STATE_DISABLED);
		else
			lv_obj_add_state(rec_play_button, LV_STATE_DISABLED);
	}
}

/* ---------------- entry --------------------------------------------- */

static int studio_start(void)
{
	if (lvgl_port_running()) {
		EAS_LOG_WRN(studio, "lvgl already running");
		return -EALREADY;
	}

	/* The LED pins reset to input mode: configure them as
	 * push-pull outputs and park them dark (active low), matching
	 * the Controls switches' unchecked state.  The RCC gate is
	 * already on from the board bring-up. */
	gpio_config(BOARD_LED_GPIO_DEV, BOARD_LED_0_PIN, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	gpio_config(BOARD_LED_GPIO_DEV, BOARD_LED_1_PIN, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	gpio_set(BOARD_LED_GPIO_DEV, BOARD_LED_0_PIN, true);
	gpio_set(BOARD_LED_GPIO_DEV, BOARD_LED_1_PIN, true);

	EAS_LOG_INF(studio, "init %s", DT_LCD->name);

	if (DT_LCD_INIT() != 0) {
		EAS_LOG_ERR(studio, "display init failed");
		return -ENODEV;
	}

	const struct device *touch = NULL;

#ifdef DT_TOUCH
	if (DT_TOUCH_INIT() != 0)
		EAS_LOG_WRN(studio, "touch init failed (display only)");
	else
		touch = DT_TOUCH;
#endif

	/* The worker owns the slow hardware: audio lifecycle and ADC
	 * polling.  Main returns into the board idle loop. */
	static struct eas_thread worker_thread;
	static char worker_stack[2048];

	if (eas_thread_create(&worker_thread, "studio", 35, worker_stack, sizeof(worker_stack),
			      studio_worker, NULL) == NULL) {
		EAS_LOG_ERR(studio, "worker thread failed");
		return -ENOMEM;
	}

	int rc = lvgl_port_start(DT_LCD, touch, studio_ui);

	if (rc != 0)
		EAS_LOG_ERR(studio, "port start failed: %d", rc);
	return rc;
}

/** Application entry (eas/app.h): overrides the board's weak
 *  main(). */
int main(void)
{
	return studio_start();
}
