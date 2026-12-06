/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Full-CJK font from the SD card through lv_fs
 *
 * Companion to font_file.h.  Two pieces live here:
 *
 *   - a minimal lv_fs driver (letter EAS_LVGL_FS_LETTER) wrapping
 *     f_open/f_close/f_read/f_lseek/f_tell -- just what upstream's
 *     binfont loader needs;
 *   - eas_lvgl_font_load_fatfs(): mount, register, create.  The
 *     bin font loads with dynamic_glyph_load = true, so its eager
 *     RAM cost is the metadata only (loca + glyph descriptors +
 *     cmap tables, allocated through lv_malloc into the port's
 *     external-SRAM heap); glyph bitmaps are f_read per render
 *     into upstream's single-glyph scratch buffer.
 *
 * ffconf.h discipline: this TU force-includes the fatfs port's
 * ffconf.h (see CMakeLists) so the FIL layout matches the fatfs
 * library's translation units exactly.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* FIL/FILINFO layouts are ffconf-dependent: pull the fatfs port's
 * ffconf.h before <ff.h> the same way the fatfs library TUs do
 * (there via a forced include).  FFCONF_DEF makes ff.h skip the
 * upstream source/ffconf.h default, whose layout could differ. */
#include "../fs/fatfs/ffconf.h"
#include <ff.h>

#include <eas/log.h>

#include "font_file.h"

EAS_LOG_REGISTER(lvfont, CONFIG_LVGL_LOG_LEVEL);

/* ---- the one FAT volume, mounted on first use ----------------------- */

static FATFS s_fatfs;
static bool s_mounted;

static bool mount_once(void)
{
	if (s_mounted)
		return true;

	/* Forced mount: reports a missing card immediately instead of
	 * deferring to the first file access. */
	if (f_mount(&s_fatfs, "", 1) != FR_OK) {
		EAS_LOG_WRN(lvfont, "no FAT volume (card absent?)");
		return false;
	}
	s_mounted = true;
	return true;
}

/* ---- lv_fs driver over FatFs ---------------------------------------- */

static void *fs_open_cb(lv_fs_drv_t *drv, const char *path, lv_fs_mode_t mode)
{
	(void)drv;

	FIL *f = lv_malloc(sizeof(*f));

	if (f == NULL)
		return NULL;

	BYTE fa = (mode == LV_FS_MODE_RD) ? FA_READ : (BYTE)(FA_READ | FA_WRITE);

	if (f_open(f, path, fa) != FR_OK) {
		lv_free(f);
		return NULL;
	}
	return f;
}

static lv_fs_res_t fs_close_cb(lv_fs_drv_t *drv, void *file_p)
{
	(void)drv;

	f_close(file_p);
	lv_free(file_p);
	return LV_FS_RES_OK;
}

static lv_fs_res_t fs_read_cb(lv_fs_drv_t *drv, void *file_p, void *buf, uint32_t btr, uint32_t *br)
{
	(void)drv;

	if (f_read(file_p, buf, (UINT)btr, (UINT *)br) != FR_OK)
		return LV_FS_RES_UNKNOWN;
	return LV_FS_RES_OK;
}

static lv_fs_res_t fs_seek_cb(lv_fs_drv_t *drv, void *file_p, uint32_t pos, lv_fs_whence_t whence)
{
	(void)drv;

	/* The binfont loader only seeks absolute positions. */
	if (whence != LV_FS_SEEK_SET)
		return LV_FS_RES_NOT_IMP;
	if (f_lseek(file_p, (FSIZE_t)pos) != FR_OK)
		return LV_FS_RES_UNKNOWN;
	return LV_FS_RES_OK;
}

static lv_fs_res_t fs_tell_cb(lv_fs_drv_t *drv, void *file_p, uint32_t *pos_p)
{
	(void)drv;

	*pos_p = (uint32_t)f_tell((FIL *)file_p);
	return LV_FS_RES_OK;
}

static lv_fs_drv_t s_fs_drv;

static void fs_register_once(void)
{
	if (s_fs_drv.letter != '\0')
		return;

	lv_fs_drv_init(&s_fs_drv);
	s_fs_drv.letter = EAS_LVGL_FS_LETTER;
	/* Upstream's bit-iterator reads the glyph stream byte by
	 * byte and seeks over bitmaps between glyph headers; the
	 * lv_fs cache makes those sequential hits and turns each
	 * refill into one multi-KB f_read (blocks-per-command
	 * latency dominates on SPI SD, so bigger reads win). */
	s_fs_drv.cache_size = 4096;
	s_fs_drv.open_cb = fs_open_cb;
	s_fs_drv.close_cb = fs_close_cb;
	s_fs_drv.read_cb = fs_read_cb;
	s_fs_drv.seek_cb = fs_seek_cb;
	s_fs_drv.tell_cb = fs_tell_cb;
	lv_fs_drv_register(&s_fs_drv);
}

/* ---- the one-call loader -------------------------------------------- */

const lv_font_t *eas_lvgl_font_load_fatfs(const char *path)
{
	if (!mount_once())
		return NULL;
	fs_register_once();

	char lpath[64];

	lv_snprintf(lpath, sizeof(lpath), "%c:/%s", EAS_LVGL_FS_LETTER, path);

	const lv_binfont_dsc_t dsc = {
		.path = lpath,
		.dynamic_glyph_load = true,
	};
	lv_font_t *font = lv_binfont_create_ex(&dsc);

	if (font == NULL) {
		EAS_LOG_ERR(lvfont, "bin font '%s' unusable", path);
		return NULL;
	}

	lv_mem_monitor_t mon;

	lv_mem_monitor(&mon);
	EAS_LOG_INF(lvfont, "'%s' up; lvgl heap %u free of %u", path, (unsigned)mon.free_size,
		    (unsigned)mon.total_size);
	return font;
}
