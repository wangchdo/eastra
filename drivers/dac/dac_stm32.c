/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 DAC driver (polled, software-triggered)
 *
 * Register-level DAC1 driver following the ALIENTEK Explorer BSP
 * (Drivers/BSP/DAC): each channel runs trigger-less (TEN = 0 --
 * a DHR write flows to the output on its own, no SWTRIG), with the
 * output buffer disabled (BOFF = 1; the reference demo drives the
 * pin directly).  The DAC sits on APB1 (42 MHz on this board); a
 * written value reaches the pin after the ~3 us settling time,
 * which bounds the output update rate near 300 kHz and makes
 * blocking single writes the right granularity for this API.
 *
 * Per channel the driver only needs the resolution (8 or 12 bits,
 * right-aligned -- chosen at dac_setup()) before writes land in the
 * matching DHR register.  Channels wired on the board are declared
 * as child nodes in the devicetree; their pins are configured to
 * analog mode at init through the generic GPIO driver.
 *
 * The RCC APB1 gate for the DAC block lives in the board's clock
 * bring-up, like every other peripheral clock.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/dac.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <sys_io.h>

#include "dac_stm32_prv.h"

/* ---------------- register map (RM0090, byte offsets) ------------- */

#define REG_CR      0x000u /* control: ENx, BOFFx, TENx per channel */
#define REG_DHR12R1 0x008u /* ch1 data, 12-bit right-aligned        */
#define REG_DHR8R1  0x010u /* ch1 data, 8-bit right-aligned         */
#define REG_DHR12R2 0x014u /* ch2 data, 12-bit right-aligned        */
#define REG_DHR8R2  0x01Cu /* ch2 data, 8-bit right-aligned         */

/* CR bits, channel 1; channel 2 shifts the same layout by 16. */
#define CR_EN1       (1u << 0) /* channel enable                        */
#define CR_BOFF1     (1u << 1) /* output buffer disable                 */
#define CR_TEN1      (1u << 2) /* trigger enable                        */
#define CR_CH2_SHIFT 16u

#define DAC_MIN_CHANNEL    1u
#define DAC_MAX_CHANNEL    2u
#define DAC_MAX_RESOLUTION 12u

/* ---------------- accessors --------------------------------------- */

static inline const struct dac_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct dac_stm32_config *)dev->config;
}

static inline struct dac_stm32_data *data_of(const struct device *dev)
{
	return (struct dac_stm32_data *)dev->data;
}

static inline uint32_t rd(uintptr_t base, unsigned reg)
{
	return sys_read32(base + reg);
}

static inline void wr(uintptr_t base, unsigned reg, uint32_t value)
{
	sys_write32(base + reg, value);
}

/** The wired descriptor for @p channel, or NULL if the board does
 *  not bring it out. */
static const struct dac_stm32_channel *wired(const struct dac_stm32_config *cfg, uint8_t channel)
{
	for (unsigned i = 0; i < cfg->num_channels; i++) {
		const struct dac_stm32_channel *c = &cfg->channels[i];

		if (c->channel == channel)
			return c;
	}
	return NULL;
}

/* ---------------- ops --------------------------------------------- */

static int dac_stm32_setup(const struct device *dev, uint8_t channel, uint8_t resolution)
{
	const struct dac_stm32_config *cfg = cfg_of(dev);
	struct dac_stm32_data *data = data_of(dev);

	if (channel < DAC_MIN_CHANNEL || channel > DAC_MAX_CHANNEL)
		return -EINVAL;
	if (resolution != 8u && resolution != DAC_MAX_RESOLUTION)
		return -ENOTSUP;
	if (wired(cfg, channel) == NULL)
		return -EINVAL;

	/* No trigger, output buffer off, enable (the BSP's
	 * DAC_TRIGGER_NONE + DAC_OUTPUTBUFFER_DISABLE + Start). */
	unsigned shift = (channel == 1u) ? 0u : CR_CH2_SHIFT;
	unsigned en = CR_EN1 << shift;
	unsigned boff = CR_BOFF1 << shift;
	unsigned ten = CR_TEN1 << shift;
	uintptr_t base = cfg->base;
	uint32_t cr = rd(base, REG_CR);

	cr &= ~(unsigned)ten;
	cr |= en | boff;
	wr(base, REG_CR, cr);

	data->resolution[channel - 1u] = resolution;
	return 0;
}

static int dac_stm32_write(const struct device *dev, uint8_t channel, uint32_t value)
{
	const struct dac_stm32_config *cfg = cfg_of(dev);
	const struct dac_stm32_data *data = data_of(dev);

	if (channel < DAC_MIN_CHANNEL || channel > DAC_MAX_CHANNEL)
		return -EINVAL;
	if (wired(cfg, channel) == NULL)
		return -EINVAL;

	uint8_t resolution = data->resolution[channel - 1u];

	if (resolution == 0u)
		return -EINVAL; /* dac_setup() must come first */
	if (value >= (1u << resolution))
		return -EINVAL;

	unsigned reg = (channel == 1u) ? (resolution == 8u ? REG_DHR8R1 : REG_DHR12R1)
				       : (resolution == 8u ? REG_DHR8R2 : REG_DHR12R2);

	wr(cfg->base, reg, value);
	return 0;
}

static int dac_stm32_write_mv(const struct device *dev, uint8_t channel, unsigned mv)
{
	const struct dac_stm32_config *cfg = cfg_of(dev);
	const struct dac_stm32_data *data = data_of(dev);

	if (channel < DAC_MIN_CHANNEL || channel > DAC_MAX_CHANNEL)
		return -EINVAL;
	if (wired(cfg, channel) == NULL)
		return -EINVAL;

	uint8_t resolution = data->resolution[channel - 1u];

	if (resolution == 0u)
		return -EINVAL;

	/* Millivolts to raw against the reference, saturating at
	 * full scale (the BSP clamps the same way). */
	uint32_t full = (1u << resolution) - 1u;
	uint32_t ref = cfg->vref_mv;

	if (ref == 0u)
		return -EINVAL;

	uint32_t raw = ((uint32_t)mv * full + ref / 2u) / ref;

	if (raw > full)
		raw = full;
	return dac_stm32_write(dev, channel, raw);
}

const struct dac_driver_ops dac_stm32_driver_ops = {
	.setup = dac_stm32_setup,
	.write = dac_stm32_write,
	.write_mv = dac_stm32_write_mv,
};

/* ---------------- init --------------------------------------------- */

int dac_stm32_device_init(struct device *dev)
{
	const struct dac_stm32_config *cfg = (const struct dac_stm32_config *)dev->config;

	if (dev == NULL || cfg == NULL || cfg->num_channels == 0)
		return -EINVAL;

	/* Own RCC gate, straight from the DT reg base. */
	{
		int rc = stm32f4_rcc_enable((uint32_t)cfg->base);

		if (rc != 0)
			return rc;
	}

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	/* Channel numbers only: the pads are analog-muxed by the
	 * board's early pinctrl pass (the dac1_pins group). */
	for (unsigned i = 0; i < cfg->num_channels; i++) {
		uint8_t channel = cfg->channels[i].channel;

		if (channel < DAC_MIN_CHANNEL || channel > DAC_MAX_CHANNEL)
			return -EINVAL;
	}

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
