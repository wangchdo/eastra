/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#ifndef EAS_LVGL_FONT_FILE_H
#define EAS_LVGL_FONT_FILE_H

#include "lvgl.h"

/* Drive letter this port registers for the FAT volume (lv_fs
 * paths look like "S:/cn16.bin"). */
#define EAS_LVGL_FS_LETTER 'S'

#ifdef __cplusplus
extern "C" {
#endif

/**
 * @brief Mount the SD volume, register its lv_fs driver and load
 *        an LVGL bin font with on-demand glyph bitmaps.
 *
 * The HZK pattern (ALIENTEK-style full font library in external
 * storage), modernized for LVGL: the bin is an lv_font_conv
 * "--format bin" file on the FAT volume; only its metadata
 * (glyph descriptors, loca, cmap -- ~370 KB for a full-CJK 16 px
 * font) is loaded, into the external-SRAM LVGL heap; every glyph
 * bitmap is read from the card when first rendered.
 *
 * Must be called from the LVGL thread (the port's allocator is
 * single-threaded by construction).
 *
 * @param path File on the volume, without the drive prefix
 *             (e.g. "cn16.bin").
 *
 * @return The font, or NULL when the volume/file/font is unusable
 *         -- callers should fall back to a built-in subset font.
 */
const lv_font_t *eas_lvgl_font_load_fatfs(const char *path);

#ifdef __cplusplus
}
#endif

#endif /* EAS_LVGL_FONT_FILE_H */
