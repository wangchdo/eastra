/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 FSMC 8080-parallel (MCU-interface) TFT LCD driver
 *
 * Drives write-only command-stream panels behind an FSMC NORSRAM
 * bank in 16-bit mode: the panel's D/CX line rides one FSMC address
 * line, so the bank window latches a register/command write at one
 * address and a data write at another (ALIENTEK's LCD_TypeDef
 * trick).  The register sequences and the ID probe waterfall below
 * follow ALIENTEK's lcd.c/lcd_ex.c (Explorer HAL examples), which
 * support the ATK-MD0430-800x480 modules: the panel this port was
 * validated against carries NT35510 (id 0x5510) or ILI9806
 * (id 0x9806); other IDs of that family are detected and rejected.
 *
 * Timings (HCLK = 168 MHz, 6 ns per cycle): reads always use the
 * slow BTR pair (ADDSET 15 / DATAST 60 -- ID probes on some clone
 * panels need it); writes use the DT-supplied BWTR pair, which the
 * ALIENTEK reference tightens to 2/2 once the controller is known.
 * Extended mode (BCR.EXTMOD) keeps read and write timing separate.
 *
 * The panel has no reset GPIO (its reset input rides the system
 * reset network) and its backlight is a plain GPIO, driven high
 * after the register bring-up completes.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/display.h>
#include <eas/drivers/gpio.h>
#include <eas/log.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <eas/thread.h>
#include <sys_io.h>

#include "fsmc_lcd_stm32_prv.h"

EAS_LOG_REGISTER(lcd, CONFIG_DISPLAY_FSMC_STM32_LOG_LEVEL);

/* ---------------- controller IDs ----------------------------------- */

#define LCD_ID_NT35510 0x5510u
#define LCD_ID_ILI9806 0x9806u

/* ---------------- init-table encoding ------------------------------- */

struct lcd_init_cmd {
	uint16_t reg; /**< Register to write (skipped for delays). */
	uint8_t len;  /**< Number of data bytes (0 for delays).    */
	const uint8_t *data;
	uint16_t delay_ms; /**< Wait this long after the entry.         */
};

/* Compound literals in static initializers are a documented GCC
 * extension (accepted by clang as well) that keeps the register
 * tables declarative. */
#define LCD_CMD(reg, ...) \
	{(reg), sizeof((const uint8_t[]){__VA_ARGS__}), (const uint8_t[]){__VA_ARGS__}, 0}
#define LCD_DELAY(ms) {0, 0, NULL, (ms)}

/* ---------------- NT35510 (4.3" 800x480, 16-bit registers) ---------- */

/* Page-1 power setup (gamma registers D1xx..D6xx follow in code --
 * all six groups carry the same 52 values). */
static const struct lcd_init_cmd nt35510_init_power[] = {
	LCD_CMD(0xF000, 0x55), LCD_CMD(0xF001, 0xAA), LCD_CMD(0xF002, 0x52), LCD_CMD(0xF003, 0x08),
	LCD_CMD(0xF004, 0x01), LCD_CMD(0xB600, 0x34), LCD_CMD(0xB601, 0x34), LCD_CMD(0xB602, 0x34),
	LCD_CMD(0xB000, 0x0D), LCD_CMD(0xB001, 0x0D), LCD_CMD(0xB002, 0x0D), LCD_CMD(0xB700, 0x24),
	LCD_CMD(0xB701, 0x24), LCD_CMD(0xB702, 0x24), LCD_CMD(0xB100, 0x0D), LCD_CMD(0xB101, 0x0D),
	LCD_CMD(0xB102, 0x0D), LCD_CMD(0xB800, 0x24), LCD_CMD(0xB801, 0x24), LCD_CMD(0xB802, 0x24),
	LCD_CMD(0xB200, 0x00), LCD_CMD(0xB900, 0x24), LCD_CMD(0xB901, 0x24), LCD_CMD(0xB902, 0x24),
	LCD_CMD(0xB300, 0x05), LCD_CMD(0xB301, 0x05), LCD_CMD(0xB302, 0x05), LCD_CMD(0xBA00, 0x34),
	LCD_CMD(0xBA01, 0x34), LCD_CMD(0xBA02, 0x34), LCD_CMD(0xB500, 0x0B), LCD_CMD(0xB501, 0x0B),
	LCD_CMD(0xB502, 0x0B), LCD_CMD(0xBC00, 0x00), LCD_CMD(0xBC01, 0xA3), LCD_CMD(0xBC02, 0x00),
	LCD_CMD(0xBD00, 0x00), LCD_CMD(0xBD01, 0xA3), LCD_CMD(0xBD02, 0x00), LCD_CMD(0xBE00, 0x00),
	LCD_CMD(0xBE01, 0x37),
};

static const uint8_t nt35510_gamma[52] = {
	0x00, 0x37, 0x00, 0x53, 0x00, 0x79, 0x00, 0x97, 0x00, 0xB1, 0x00, 0xD5, 0x00,
	0xF4, 0x01, 0x23, 0x01, 0x49, 0x01, 0x87, 0x01, 0xB6, 0x02, 0x00, 0x02, 0x3B,
	0x02, 0x3D, 0x02, 0x75, 0x02, 0xB1, 0x02, 0xD5, 0x03, 0x09, 0x03, 0x28, 0x03,
	0x52, 0x03, 0x6B, 0x03, 0x8D, 0x03, 0xA2, 0x03, 0xBB, 0x03, 0xC1, 0x03, 0xC1,
};

/* Page-0 panel configuration for 480x800 and the exit sequence. */
static const struct lcd_init_cmd nt35510_init_panel[] = {
	LCD_CMD(0xF000, 0x55), LCD_CMD(0xF001, 0xAA),
	LCD_CMD(0xF002, 0x52), LCD_CMD(0xF003, 0x08),
	LCD_CMD(0xF004, 0x00), LCD_CMD(0xB000, 0x00),
	LCD_CMD(0xB001, 0x05), LCD_CMD(0xB002, 0x02),
	LCD_CMD(0xB003, 0x05), LCD_CMD(0xB004, 0x02),
	LCD_CMD(0xB600, 0x08), LCD_CMD(0xB500, 0x50), /* panel: 0x50 = 480x800 */
	LCD_CMD(0xB600, 0x05), LCD_CMD(0xB700, 0x00),
	LCD_CMD(0xB701, 0x00), LCD_CMD(0xB800, 0x01),
	LCD_CMD(0xB801, 0x05), LCD_CMD(0xB802, 0x05),
	LCD_CMD(0xB803, 0x05), LCD_CMD(0xBC00, 0x02),
	LCD_CMD(0xBC01, 0x00), LCD_CMD(0xBC02, 0x00),
	LCD_CMD(0xCC00, 0x03), LCD_CMD(0xCC01, 0x00),
	LCD_CMD(0xCC02, 0x00), LCD_CMD(0xBD00, 0x01),
	LCD_CMD(0xBD01, 0x84), LCD_CMD(0xBD02, 0x07),
	LCD_CMD(0xBD03, 0x31), LCD_CMD(0xBD04, 0x00),
	LCD_CMD(0xBA00, 0x01), LCD_CMD(0xFF00, 0xAA),
	LCD_CMD(0xFF01, 0x55), LCD_CMD(0xFF02, 0x25),
	LCD_CMD(0xFF03, 0x01), LCD_CMD(0x3600, 0x40),
	LCD_CMD(0x3500, 0x00), LCD_CMD(0x3A00, 0x05), /* RGB565 */
	LCD_CMD(0x1100),                              /* sleep out */
	LCD_DELAY(120),        LCD_CMD(0x2900),       /* display on */
	LCD_DELAY(10),
};

/* ---------------- ILI9806 (4.3" 800x480, 8-bit registers) ----------- */

static const struct lcd_init_cmd ili9806_init[] = {
	LCD_CMD(0xFF, 0xFF, 0x98, 0x06), /* EXTC command set enable */
	LCD_CMD(0xBC, 0x01, 0x0F, 0x61, 0xFF, 0x01, 0x01, 0x0B, 0x10, 0x37, 0x63, 0xFF, 0xFF, 0x01,
		0x01, 0x00, 0x00, 0xFF, 0x52, 0x01, 0x00, 0x40),
	LCD_CMD(0xBD, 0x01, 0x23, 0x45, 0x67, 0x01, 0x23, 0x45, 0x67),
	LCD_CMD(0xBE, 0x00, 0x01, 0xAB, 0x60, 0x22, 0x22, 0x22, 0x22, 0x22),
	LCD_CMD(0xC7, 0x36),
	LCD_CMD(0xED, 0x7F, 0x0F),
	LCD_CMD(0xC0, 0x0F, 0x0B, 0x0A),
	LCD_CMD(0xFC, 0x08),
	LCD_CMD(0xDF, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20),
	LCD_CMD(0xF3, 0x74),
	LCD_CMD(0xB4, 0x00, 0x00, 0x00),
	LCD_CMD(0xF7, 0x82), /* resolution: 480x800 */
	LCD_CMD(0xB1, 0x00, 0x13, 0x13),
	LCD_CMD(0xF2, 0x80, 0x04, 0x40, 0x28),
	LCD_CMD(0xC1, 0x17, 0x88, 0x88, 0x20),
	LCD_CMD(0xE0, 0x00, 0x0A, 0x12, 0x10, 0x0E, 0x20, 0xCC, 0x07, 0x06, 0x0B, 0x0E, 0x0F, 0x0D,
		0x15, 0x10, 0x00),
	LCD_CMD(0xE1, 0x00, 0x0B, 0x13, 0x0D, 0x0E, 0x1B, 0x71, 0x06, 0x06, 0x0A, 0x0F, 0x0E, 0x0F,
		0x15, 0x0C, 0x00),
	LCD_CMD(0x2A, 0x00, 0x00, 0x01, 0xDF),
	LCD_CMD(0x2B, 0x00, 0x00, 0x03, 0x1F),
	LCD_CMD(0x3A, 0x55), /* RGB565 */
	LCD_CMD(0x36, 0x00),
	LCD_CMD(0x11), /* sleep out */
	LCD_DELAY(120),
	LCD_CMD(0x29), /* display on */
	LCD_DELAY(20),
	LCD_CMD(0x2C),
};

/* ---------------- bus primitives ------------------------------------ */

static inline const struct fsmc_lcd_config *cfg_of(const struct device *dev)
{
	return (const struct fsmc_lcd_config *)dev->config;
}

static inline struct fsmc_lcd_data *data_of(const struct device *dev)
{
	return (struct fsmc_lcd_data *)dev->data;
}

static inline void lcd_wr_cmd(struct fsmc_lcd_data *d, uint16_t cmd)
{
	*(volatile uint16_t *)d->cmd_addr = cmd;
}

static inline void lcd_wr_data16(struct fsmc_lcd_data *d, uint16_t v)
{
	*(volatile uint16_t *)d->data_addr = v;
}

static inline uint16_t lcd_rd_data16(struct fsmc_lcd_data *d)
{
	volatile uint16_t v = *(volatile uint16_t *)d->data_addr;

	/* Read recovery: ID probes on clone panels misread without a
	 * couple of bus turns after the data latch. */
	for (volatile unsigned int i = 0; i < 2u; i++)
		;
	return v;
}

/** Write one register of either addressing width (16-bit regs:
 *  NT35510; 8-bit: ILI9806). */
static void lcd_wr_reg(struct fsmc_lcd_data *d, uint16_t reg, uint8_t val)
{
	lcd_wr_cmd(d, reg);
	lcd_wr_data16(d, val);
}

static void lcd_run_init_seq(struct fsmc_lcd_data *d, const struct lcd_init_cmd *seq, size_t len)
{
	for (size_t i = 0; i < len; i++) {
		lcd_wr_cmd(d, seq[i].reg);
		for (unsigned int b = 0; b < seq[i].len; b++)
			lcd_wr_data16(d, seq[i].data[b]);
		if (seq[i].delay_ms != 0u)
			eas_thread_sleep(seq[i].delay_ms);
	}
}

/* ---------------- FSMC bank setup ----------------------------------- */

/* Bank N: BCR at 0xA0000000 + 0x8*(N-1), BTR 4 bytes later, BWTR
 * at 0xA0000104 + 0x8*(N-1) (RM0090 FSMC register map). */
#define FSMC_BCR(bank)  (0xA0000000u + 0x8u * ((bank) - 1u))
#define FSMC_BTR(bank)  (FSMC_BCR(bank) + 0x4u)
#define FSMC_BWTR(bank) (0xA0000104u + 0x8u * ((bank) - 1u))

#define FSMC_BCR_MBKEN    (1u << 0)
#define FSMC_BCR_MWID_16  (1u << 4)
#define FSMC_BCR_WREN     (1u << 12)
#define FSMC_BCR_EXTMOD   (1u << 14)
#define FSMC_BTR_ADDSET_m 0xFu
#define FSMC_BTR_DATAST_m 0xFFu

static void fsmc_lcd_bank_init(const struct fsmc_lcd_config *cfg)
{
	uint32_t bcr = FSMC_BCR_MWID_16 | FSMC_BCR_WREN | FSMC_BCR_EXTMOD;

	/* Program with MBKEN clear, then enable (RM0090 rule).  Read
	 * timing in BTR, write timing in BWTR, both access mode A
	 * (asynchronous SRAM-like, the 8080 cycle shape). */
	sys_write32(FSMC_BCR(cfg->bank), bcr);
	sys_write32(FSMC_BTR(cfg->bank),
		    ((uint32_t)(cfg->read_addset & FSMC_BTR_ADDSET_m) << 0) |
			    ((uint32_t)(cfg->read_datast & FSMC_BTR_DATAST_m) << 8));
	sys_write32(FSMC_BWTR(cfg->bank),
		    ((uint32_t)(cfg->addset & FSMC_BTR_ADDSET_m) << 0) |
			    ((uint32_t)(cfg->datast & FSMC_BTR_DATAST_m) << 8));
	sys_write32(FSMC_BCR(cfg->bank), bcr | FSMC_BCR_MBKEN);
}

/* ---------------- controller ID probe -------------------------------- */

/** Four-byte identity read (dummy, b1, b2, b3) -> (b2 << 8) | b3. */
static uint16_t lcd_probe_read4(struct fsmc_lcd_data *d, uint16_t cmd)
{
	lcd_wr_cmd(d, cmd);
	(void)lcd_rd_data16(d); /* dummy */
	(void)lcd_rd_data16(d);
	uint16_t hi = lcd_rd_data16(d) & 0xFFu;
	uint16_t lo = lcd_rd_data16(d) & 0xFFu;

	return (uint16_t)((hi << 8) | lo);
}

/** Single-byte identity read after a command (no dummy). */
static uint16_t lcd_probe_read1(struct fsmc_lcd_data *d, uint16_t cmd)
{
	lcd_wr_cmd(d, cmd);
	return lcd_rd_data16(d) & 0xFFu;
}

/* ALIENTEK's probe waterfall, trimmed to the 800x480 4.3" family.
 * Unlocking the SSD1963-style page first is also how the NT35510
 * (a Novatek core sharing that register layout) exposes its ID. */
static uint16_t lcd_probe_id(struct fsmc_lcd_data *d)
{
	uint16_t id = lcd_probe_read4(d, 0xD3);

	if (id == 0x9341u || id == 0x7796u || id == 0x9806u)
		return id;

	id = lcd_probe_read4(d, 0x04);
	if (id == 0x8552u)
		return 0x7789u; /* ST7789 reports an alias ID */

	id = lcd_probe_read4(d, 0xD4);
	if (id == 0x5310u)
		return id;

	lcd_wr_reg(d, 0xF000, 0x55);
	lcd_wr_reg(d, 0xF001, 0xAA);
	lcd_wr_reg(d, 0xF002, 0x52);
	lcd_wr_reg(d, 0xF003, 0x08);
	lcd_wr_reg(d, 0xF004, 0x01);
	uint16_t lo = lcd_probe_read1(d, 0xC500);
	uint16_t hi = lcd_probe_read1(d, 0xC501);
	eas_thread_sleep(5);

	return (uint16_t)((hi << 8) | lo);
}

/* ---------------- orientation --------------------------------------- */

/* Landscape (X on the long axis) reads the direction codes through
 * this permutation -- ALIENTEK's scan_dir() remap for dir == 1. */
static const uint8_t scan_dir_landscape_remap[8] = {
	6, 7, 4, 5, 1, 0, 3, 2,
};

static uint16_t lcd_madctl_of(uint8_t dir)
{
	switch (dir) {
		case DISPLAY_SCAN_L2R_U2D:
			return (0u << 7) | (0u << 6) | (0u << 5);
		case DISPLAY_SCAN_L2R_D2U:
			return (1u << 7) | (0u << 6) | (0u << 5);
		case DISPLAY_SCAN_R2L_U2D:
			return (0u << 7) | (1u << 6) | (0u << 5);
		case DISPLAY_SCAN_R2L_D2U:
			return (1u << 7) | (1u << 6) | (0u << 5);
		case DISPLAY_SCAN_U2D_L2R:
			return (0u << 7) | (0u << 6) | (1u << 5);
		case DISPLAY_SCAN_U2D_R2L:
			return (0u << 7) | (1u << 6) | (1u << 5);
		case DISPLAY_SCAN_D2U_L2R:
			return (1u << 7) | (0u << 6) | (1u << 5);
		case DISPLAY_SCAN_D2U_R2L:
			return (1u << 7) | (1u << 6) | (1u << 5);
	}
	return 0u;
}

static void lcd_set_orientation(struct device *dev)
{
	const struct fsmc_lcd_config *cfg = cfg_of(dev);
	struct fsmc_lcd_data *d = data_of(dev);
	bool wide = (d->id == LCD_ID_NT35510);
	uint8_t dir = cfg->scan_dir;

	/* Keep X on the visible long axis: native portrait + MV-swap
	 * gives landscape, exactly the ALIENTEK display_dir(1) view. */
	if (cfg->panel_height > cfg->panel_width)
		dir = scan_dir_landscape_remap[dir & 7u];

	uint16_t madctl = lcd_madctl_of(dir);

	lcd_wr_cmd(d, wide ? 0x3600 : 0x36);
	lcd_wr_data16(d, madctl);

	if ((madctl & 0x20u) != 0u) {
		d->width = cfg->panel_height;
		d->height = cfg->panel_width;
	} else {
		d->width = cfg->panel_width;
		d->height = cfg->panel_height;
	}
}

/* ---------------- display ops --------------------------------------- */

static int fsmc_lcd_on(const struct device *dev)
{
	gpio_set(cfg_of(dev)->bl_bank, cfg_of(dev)->bl_pin, true);
	return 0;
}

static int fsmc_lcd_off(const struct device *dev)
{
	gpio_set(cfg_of(dev)->bl_bank, cfg_of(dev)->bl_pin, false);
	return 0;
}

static int fsmc_lcd_get_info(const struct device *dev, struct display_info *info)
{
	const struct fsmc_lcd_data *d = data_of(dev);

	if (info == NULL)
		return -EINVAL;
	info->width = d->width;
	info->height = d->height;
	return 0;
}

static int fsmc_lcd_set_window(const struct device *dev, uint16_t x0, uint16_t y0, uint16_t x1,
			       uint16_t y1)
{
	struct fsmc_lcd_data *d = data_of(dev);

	if (x1 < x0 || y1 < y0)
		return -EINVAL;

	if (d->id == LCD_ID_NT35510) {
		/* One byte per half-word register, MSB first. */
		lcd_wr_reg(d, 0x2A00, (uint8_t)(x0 >> 8));
		lcd_wr_reg(d, 0x2A01, (uint8_t)x0);
		lcd_wr_reg(d, 0x2A02, (uint8_t)(x1 >> 8));
		lcd_wr_reg(d, 0x2A03, (uint8_t)x1);
		lcd_wr_reg(d, 0x2B00, (uint8_t)(y0 >> 8));
		lcd_wr_reg(d, 0x2B01, (uint8_t)y0);
		lcd_wr_reg(d, 0x2B02, (uint8_t)(y1 >> 8));
		lcd_wr_reg(d, 0x2B03, (uint8_t)y1);
	} else {
		lcd_wr_cmd(d, 0x2A);
		lcd_wr_data16(d, (uint16_t)(x0 >> 8));
		lcd_wr_data16(d, x0);
		lcd_wr_data16(d, (uint16_t)(x1 >> 8));
		lcd_wr_data16(d, x1);
		lcd_wr_cmd(d, 0x2B);
		lcd_wr_data16(d, (uint16_t)(y0 >> 8));
		lcd_wr_data16(d, y0);
		lcd_wr_data16(d, (uint16_t)(y1 >> 8));
		lcd_wr_data16(d, y1);
	}
	return 0;
}

static int fsmc_lcd_write(const struct device *dev, const uint16_t *pixels, size_t count)
{
	struct fsmc_lcd_data *d = data_of(dev);

	if (pixels == NULL)
		return -EINVAL;

	lcd_wr_cmd(d, d->id == LCD_ID_NT35510 ? 0x2C00 : 0x2C);

	/* One 16-bit FSMC write per pixel; the bus runs the BWTR
	 * timing tightened at init (~12 ns setup per cycle). */
	for (size_t i = 0; i < count; i++)
		*(volatile uint16_t *)d->data_addr = pixels[i];
	return 0;
}

const struct display_driver_ops fsmc_lcd_driver_ops = {
	.on = fsmc_lcd_on,
	.off = fsmc_lcd_off,
	.get_info = fsmc_lcd_get_info,
	.set_window = fsmc_lcd_set_window,
	.write = fsmc_lcd_write,
};

/* ---------------- init ----------------------------------------------- */

int fsmc_lcd_device_init(struct device *dev)
{
	if (dev == NULL || cfg_of(dev) == NULL)
		return -1;

	const struct fsmc_lcd_config *cfg = cfg_of(dev);
	struct fsmc_lcd_data *d = data_of(dev);

	/* Register/command latch: the ALIENTEK LCD_BASE placement --
	 * data at base | (1 << rs_bit) * 2, command one below it. */
	d->data_addr = cfg->base + ((uintptr_t)1 << cfg->rs_bit) * 2u;
	d->cmd_addr = d->data_addr - 2u;

	int rc = stm32f4_rcc_enable(0xA0000000u);
	if (rc != 0)
		return rc;

	/* Backlight off while bringing the panel up. */
	gpio_config(cfg->bl_bank, cfg->bl_pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	gpio_set(cfg->bl_bank, cfg->bl_pin, false);

	fsmc_lcd_bank_init(cfg);
	eas_thread_sleep(50);

	d->id = lcd_probe_id(d);
	if (d->id != LCD_ID_NT35510 && d->id != LCD_ID_ILI9806) {
		/* Some modules never answer the ID reads (read path
		 * disabled or flaky) but drive the bus low on data
		 * reads -- a live, write-only panel.  The ATK-MD0430
		 * family's 4.3" 800x480 is NT35510 per its hardware
		 * docs; fall back to bringing that up blind rather
		 * than declaring the panel absent. */
		if (lcd_probe_read4(d, 0xD3) == 0x0000u) {
			EAS_LOG_WRN(lcd, "id unreadable, assuming NT35510");
			d->id = LCD_ID_NT35510;
		} else {
			EAS_LOG_ERR(lcd, "unsupported controller id 0x%04x", d->id);
			return -ENODEV;
		}
	}

	if (d->id == LCD_ID_NT35510) {
		lcd_run_init_seq(d, nt35510_init_power,
				 sizeof(nt35510_init_power) / sizeof(nt35510_init_power[0]));
		for (unsigned int g = 0; g < 6u; g++)
			for (unsigned int i = 0; i < sizeof(nt35510_gamma); i++)
				lcd_wr_reg(d, (uint16_t)(0xD100u + 0x100u * g + i),
					   nt35510_gamma[i]);
		lcd_run_init_seq(d, nt35510_init_panel,
				 sizeof(nt35510_init_panel) / sizeof(nt35510_init_panel[0]));
	} else {
		lcd_run_init_seq(d, ili9806_init, sizeof(ili9806_init) / sizeof(ili9806_init[0]));
	}

	/* Write timing stays at the conservative DT values: this
	 * clone panel (unlike the original NT35510 the ALIENTEK
	 * reference tightens to 2/2 after init) drops register and
	 * GRAM writes at 12 ns cycles, leaving the last frame
	 * stranded in GRAM.  9/9 (~114 ns per pixel write) still
	 * fills the 800x480 panel in under 100 ms. */
	lcd_set_orientation(dev);

	/* Clear the window to black before the backlight comes on. */
	fsmc_lcd_set_window(dev, 0, 0, (uint16_t)(d->width - 1u), (uint16_t)(d->height - 1u));
	lcd_wr_cmd(d, d->id == LCD_ID_NT35510 ? 0x2C00 : 0x2C);
	for (size_t i = 0; i < (size_t)d->width * d->height; i++)
		*(volatile uint16_t *)d->data_addr = 0x0000;

	gpio_set(cfg->bl_bank, cfg->bl_pin, true);

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
