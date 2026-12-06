/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Broadcom BCM2711 GPIO controller driver
 *
 * A small, self-contained driver for the BCM2711 GPIO bank (54
 * header pins plus the boot/SD pins, 58 in total) that plugs into the
 * generic @ref gpio_driver_ops abstraction defined in
 * @c <eas/drivers/gpio.h>.
 *
 * Register walkthrough (BCM2711 ARM Peripherals manual, chapter 5;
 * every register is 32-bit, byte offsets from the bank base):
 *
 *   GPFSEL0..5   0x000..  Function select: 10 pins per register,
 *                        3 bits per pin (8 values).  0 = input,
 *                        1 = output, 2..7 = alternate functions
 *                        ALT5..ALT0 (note the scrambled encoding --
 *                        that is why enum gpio_mode carries the
 *                        hardware value directly).
 *   GPSET0/1     0x01C   Write 1 to drive a pin high (write-only:
 *                        reads fault in the QEMU model).
 *   GPCLR0/1     0x028   Write 1 to drive a pin low (write-only).
 *   GPLEV0/1     0x034   Read the pin's current level.
 *   PUP_PDN_CNTRL_REG0..3  0x0E4  BCM2711-style pull control:
 *                        16 pins per register, 2 bits per pin
 *                        (00 none, 01 up, 10 down).  (The legacy
 *                        GPPUD clocking dance of the BCM2835 is gone.)
 *
 * QEMU model notes (hw/gpio/bcm2838_gpio.c): GPFSEL, GPSET/GPCLR,
 * GPLEV and the pull registers are implemented; the edge-detect
 * registers (GPEDS/GPREN/GPFEN/...) are stubs and the model has no
 * IRQ line at all, so pin-change interrupts are not possible here.
 * GPLEV reads back the model's internal level copy, so an output pin
 * can be observed by reading its own level -- handy for testing.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <sys_io.h>

#include "bcm2711_gpio_prv.h"

/* ---------------- register map (byte offsets) ---------------- */

#define REG_GPFSEL(n)  (0x000u + (n) * 4u) /* 0..5: function select      */
#define REG_GPSET(n)   (0x01Cu + (n) * 4u) /* 0..1: set output (W-only)  */
#define REG_GPCLR(n)   (0x028u + (n) * 4u) /* 0..1: clear output (W-only)*/
#define REG_GPLEV(n)   (0x034u + (n) * 4u) /* 0..1: pin level (R)        */
#define REG_PUP_PDN(n) (0x0E4u + (n) * 4u) /* 0..3: pull control         */

#define GPFSEL_PINS_PER_REG 10u /* 3 bits each                            */
#define PUP_PINS_PER_REG    16u /* 2 bits each                            */

/* ---------------- accessors --------------------------------------- */

static inline const struct bcm2711_gpio_config *cfg_of(const struct device *dev)
{
	return (const struct bcm2711_gpio_config *)dev->config;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

/* ---------------- ops --------------------------------------------- */

static int bcm2711_gpio_config(const struct device *dev, unsigned pin, enum gpio_mode mode,
			       enum gpio_pull pull)
{
	const struct bcm2711_gpio_config *cfg = cfg_of(dev);

	if (pin >= cfg->npins)
		return -EINVAL;

	/* Function select: 3 bits per pin inside GPFSEL<pin/10>. */
	uint32_t fsel_reg = REG_GPFSEL(pin / GPFSEL_PINS_PER_REG);
	unsigned shift = (pin % GPFSEL_PINS_PER_REG) * 3u;

	uint32_t val = rd(dev, fsel_reg);
	val &= ~(0x7u << shift);
	val |= ((uint32_t)mode & 0x7u) << shift;
	wr(dev, fsel_reg, val);

	/* Pull: 2 bits per pin inside PUP_PDN_CNTRL_REG<pin/16>. */
	uint32_t pup_reg = REG_PUP_PDN(pin / PUP_PINS_PER_REG);
	shift = (pin % PUP_PINS_PER_REG) * 2u;

	val = rd(dev, pup_reg);
	val &= ~(0x3u << shift);
	val |= ((uint32_t)pull & 0x3u) << shift;
	wr(dev, pup_reg, val);

	return 0;
}

static int bcm2711_gpio_set(const struct device *dev, unsigned pin, bool value)
{
	const struct bcm2711_gpio_config *cfg = cfg_of(dev);

	if (pin >= cfg->npins)
		return -EINVAL;

	/* GPSET/GPCLR are write-1-to-act and write-only; the register
	 * word is selected by pin/32 and the bit by pin%32. */
	unsigned reg = pin / 32u;
	uint32_t bit = 1u << (pin % 32u);

	wr(dev, value ? REG_GPSET(reg) : REG_GPCLR(reg), bit);
	return 0;
}

static int bcm2711_gpio_get(const struct device *dev, unsigned pin)
{
	const struct bcm2711_gpio_config *cfg = cfg_of(dev);

	if (pin >= cfg->npins)
		return -EINVAL;

	uint32_t bit = rd(dev, REG_GPLEV(pin / 32u)) >> (pin % 32u);
	return (int)(bit & 1u);
}

/* ---------------- ops table --------------------------------------- */

const struct gpio_driver_ops bcm2711_gpio_driver_ops = {
	.config = bcm2711_gpio_config,
	.set = bcm2711_gpio_set,
	.get = bcm2711_gpio_get,
};
