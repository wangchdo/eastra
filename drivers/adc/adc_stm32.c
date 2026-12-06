/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 ADC driver (polling, single-shot)
 *
 * Register-level ADC1 driver following the ALIENTEK Explorer BSP
 * (Drivers/BSP/ADC): the ADC clock runs at PCLK2 divided by the
 * devicetree adc-clock-div (21 MHz at /4 on this board), conversions
 * are 12-bit right-aligned, software-triggered single shots with the
 * longest sample time (480 cycles -- the potentiometer wiper and its
 * routing deserve the settling time), polled to end-of-conversion.
 *
 * Per read the driver reprograms the regular sequence to exactly one
 * channel -- the hardware has no meaningful "channel state" beyond
 * that, so adc_setup() only validates.  Channels wired on the board
 * are declared as child nodes in the devicetree; their pins are
 * configured to analog mode at init through the generic GPIO driver.
 *
 * The RCC APB2 gate for the ADC block lives in the board's clock
 * bring-up, like every other peripheral clock.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/adc.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <sys_io.h>

#include "adc_stm32_prv.h"

/* ---------------- register map (RM0090, byte offsets) ------------- */

#define REG_SR    0x000u /* status                             */
#define REG_CR1   0x004u /* control 1: RES 12-bit, scan        */
#define REG_CR2   0x008u /* control 2: ADON, SWSTART           */
#define REG_SMPR1 0x00Cu /* sample times, channels 10..18     */
#define REG_SMPR2 0x010u /* sample times, channels 0..9       */
#define REG_SQR1  0x02Cu /* regular sequence: length L         */
#define REG_SQR3  0x034u /* regular sequence: SQ1..SQ6         */
#define REG_DR    0x04Cu /* regular data (read clears EOC)     */
#define REG_CCR   0x304u /* common: ADCPRE clock prescaler     */

#define SR_EOC (1u << 1) /* end of conversion                  */

#define CR1_RES_12B (0u << 24) /* 12-bit resolution             */

#define CR2_ADON    (1u << 0)  /* ADC enable / power-up          */
#define CR2_SWSTART (1u << 30) /* start conversion (regular seq.) */

#define SQR1_L_ONE (0u << 20) /* regular sequence length = 1    */

#define CCR_ADCPRE_SHIFT 16u /* ADCPRE: 00=/2 01=/4 10=/6 11=/8 */
#define CCR_ADCPRE_MASK  (3u << CCR_ADCPRE_SHIFT)

#define SMP_480_CYCLES 7u  /* longest sample time, 3-bit field   */
#define SMPR_CH10      10u /* SMPR1 starts at channel 10         */

#define ADC_MAX_CHANNEL 18u   /* channels 0..18 on the F407         */
#define ADC_FULL_SCALE  4095u /* 12 bits                          */

/* ---------------- accessors --------------------------------------- */

static inline uintptr_t base_of(const struct device *dev)
{
	const struct adc_stm32_config *cfg = (const struct adc_stm32_config *)dev->config;

	return cfg->base;
}

static inline uint32_t rd(uintptr_t base, unsigned reg)
{
	return sys_read32(base + reg);
}

static inline void wr(uintptr_t base, unsigned reg, uint32_t value)
{
	sys_write32(base + reg, value);
}

static inline void set_smp(uintptr_t base, uint8_t channel, uint32_t smp)
{
	/* 3-bit sample-time field per channel: 0..9 live in SMPR2,
	 * 10..18 in SMPR1. */
	unsigned reg = channel < SMPR_CH10 ? REG_SMPR2 : REG_SMPR1;
	unsigned idx = channel < SMPR_CH10 ? channel : (unsigned)channel - SMPR_CH10;
	uint32_t shift = idx * 3u;
	uint32_t v = rd(base, reg);

	v &= ~(0x7u << shift);
	v |= smp << shift;
	wr(base, reg, v);
}

/* ---------------- ops --------------------------------------------- */

static int adc_stm32_setup(const struct device *dev, uint8_t channel)
{
	(void)dev;

	if (channel > ADC_MAX_CHANNEL)
		return -EINVAL;
	return 0;
}

static int adc_stm32_read(const struct device *dev, uint8_t channel)
{
	uintptr_t base = base_of(dev);

	if (channel > ADC_MAX_CHANNEL)
		return -EINVAL;

	/* Longest sample time, then a one-channel regular sequence. */
	set_smp(base, channel, SMP_480_CYCLES);
	wr(base, REG_SQR1, SQR1_L_ONE);
	wr(base, REG_SQR3, channel);

	/* Software start: SWSTART launches the regular sequence. */
	wr(base, REG_CR2, rd(base, REG_CR2) | CR2_SWSTART);

	/* A conversion takes ~20 us at 21 MHz / 492 cycles; wait for
	 * EOC with a generous (tick-free) spin, then read DR -- the
	 * read clears EOC. */
	for (unsigned spin = 0; spin < 1000000u; spin++) {
		if (rd(base, REG_SR) & SR_EOC) {
			uint32_t v = rd(base, REG_DR);

			return (int)(v & ADC_FULL_SCALE);
		}
	}
	return -ETIMEDOUT;
}

static int adc_stm32_read_avg(const struct device *dev, uint8_t channel, unsigned times)
{
	uint32_t sum = 0;

	if (times == 0u)
		return -EINVAL;

	for (unsigned t = 0; t < times; t++) {
		int v = adc_stm32_read(dev, channel);

		if (v < 0)
			return v;
		sum += (uint32_t)v;
	}
	return (int)(sum / times);
}

static int adc_stm32_read_mv(const struct device *dev, uint8_t channel)
{
	const struct adc_stm32_config *cfg = (const struct adc_stm32_config *)dev->config;
	int raw = adc_stm32_read(dev, channel);

	if (raw < 0)
		return raw;
	return ((int32_t)raw * cfg->vref_mv + ADC_FULL_SCALE / 2) / ADC_FULL_SCALE;
}

const struct adc_driver_ops adc_stm32_driver_ops = {
	.setup = adc_stm32_setup,
	.read = adc_stm32_read,
	.read_avg = adc_stm32_read_avg,
	.read_mv = adc_stm32_read_mv,
};

/* ---------------- init --------------------------------------------- */

int adc_stm32_device_init(struct device *dev)
{
	uintptr_t base = base_of(dev);
	const struct adc_stm32_config *cfg = (const struct adc_stm32_config *)dev->config;

	if (dev == NULL || cfg == NULL || cfg->num_channels == 0)
		return -EINVAL;

	/* Own RCC gate, straight from the DT reg base. */
	{
		int rc = stm32f4_rcc_enable((uint32_t)base);

		if (rc != 0)
			return rc;
	}

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	/* ADC clock prescaler, common across the ADC pair. */
	{
		uint32_t div = cfg->clock_div;
		uint32_t pre;

		if (div == 2u)
			pre = 0u;
		else if (div == 4u)
			pre = 1u;
		else if (div == 6u)
			pre = 2u;
		else if (div == 8u)
			pre = 3u;
		else
			return -EINVAL;

		uint32_t ccr = rd(base, REG_CCR);

		ccr &= ~CCR_ADCPRE_MASK;
		ccr |= pre << CCR_ADCPRE_SHIFT;
		wr(base, REG_CCR, ccr);
	}

	/* 12-bit right-aligned, no scan, no continuous: software single
	 * shots only, one channel reprogrammed per read. */
	wr(base, REG_CR1, CR1_RES_12B);
	wr(base, REG_CR2, CR2_ADON);

	/* Channel numbers only: the pads are analog-muxed by the
	 * board's early pinctrl pass (the adc1_pins group). */
	for (unsigned i = 0; i < cfg->num_channels; i++) {
		if (cfg->channels[i].channel > ADC_MAX_CHANNEL)
			return -EINVAL;
	}

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
