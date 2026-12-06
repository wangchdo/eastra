/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 GPIO controller driver
 *
 * A small, self-contained driver for one STM32 GPIO port (GPIOA..I,
 * 16 pins each) that plugs into the generic @ref gpio_driver_ops
 * abstraction defined in @c <eas/drivers/gpio.h>.
 *
 * Register walkthrough (RM0090 chapter 8, same layout on the L4
 * generation; every register is 32-bit, byte offsets from the port
 * base -- GPIOA at 0x40020000, +0x400 per port on F4):
 *
 *   MODER   0x00  Mode: 2 bits per pin (00 input, 01 output,
 *                 10 alternate, 11 analog).
 *   OTYPER  0x04  Output type: 0 push-pull, 1 open-drain (per pin).
 *   OSPEEDR 0x08  Output speed: 2 bits per pin.
 *   PUPDR   0x0C  Pull: 2 bits per pin (00 none, 01 up, 10 down) --
 *                 the @ref gpio_pull encoding, carried verbatim.
 *   IDR     0x10  Pin level input (ro).
 *   ODR     0x14  Output data register.
 *   BSRR    0x18  Atomic set (bits 0-15) / reset (bits 16-31).
 *   AFRL/H  0x20/0x24  Alternate function number, 4 bits per pin,
 *                 AF0..AF15, passed as GPIO_ALT(n).
 *
 * Configuration policy (keep the driver board-agnostic): the
 * peripheral clock (RCC AHB1ENR on F4 / AHB2ENR on L4) belongs to
 * board-level bring-up, exactly like the USART driver; outputs are
 * always push-pull, the slew rate stays at the reset default until
 * the optional set_speed op runs, and analog mode arrives as
 * GPIO_DIR_ANALOG (MODER = 11).  Pin muxing is exclusive by nature:
 * configuring a pin that belongs to a peripheral breaks that
 * peripheral -- CONFIG_GPIO_STM32_CLAIM_CHECK makes such overlaps
 * visible (a printk warning, the new claim still wins).
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <sys_io.h>

#include "gpio_stm32_prv.h"

/* ---------------- register map (byte offsets) ---------------- */

#define REG_MODER   0x00u /* 2 bits per pin: mode                    */
#define REG_OTYPER  0x04u /* 1 bit per pin: 0 push-pull, 1 open-drain */
#define REG_OSPEEDR 0x08u /* 2 bits per pin: slew rate             */
#define REG_PUPDR   0x0Cu /* 2 bits per pin: pull                    */
#define REG_IDR     0x10u /* pin levels (ro)                         */
#define REG_BSRR    0x18u /* atomic set/reset                        */
#define REG_AFRL    0x20u /* AF number, pins 0..7                    */
#define REG_AFRH    0x24u /* AF number, pins 8..15                   */

/* MODER encodings. */
#define MODER_INPUT  0u
#define MODER_OUTPUT 1u
#define MODER_AF     2u
#define MODER_ANALOG 3u

/* ---------------- accessors --------------------------------------- */

static inline const struct gpio_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct gpio_stm32_config *)dev->config;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t v)
{
	sys_write32(cfg_of(dev)->base + reg, v);
}

/* Read-modify-write a 2-bit-per-pin field (MODER / PUPDR). */
static void wr_pin_field(const struct device *dev, unsigned reg, unsigned pin, uint32_t val)
{
	uint32_t shift = pin * 2u;

	uint32_t v = rd(dev, reg);

	v &= ~(0x3u << shift);
	v |= val << shift;
	wr(dev, reg, v);
}

/* ---------------- claim check (debug aid) ------------------------ */

#ifdef CONFIG_GPIO_STM32_CLAIM_CHECK
#include <eas/sys/printk.h>
#include <eas/log.h>

EAS_LOG_REGISTER(gpio, CONFIG_GPIO_STM32_LOG_LEVEL);

/* F4 AHB1 (GPIOA 0x40020000..) and L4 AHB2 (0x48000000..) place the
 * banks +0x400 apart; GPIO_STM32_NUM_BANKS covers the widest family
 * member (F4: GPIOA..I). */
#define GPIO_STM32_NUM_BANKS 9u

static uint32_t gpio_stm32_claims[GPIO_STM32_NUM_BANKS];

static unsigned gpio_stm32_bank_index(uintptr_t base)
{
	uintptr_t origin = base >= 0x48000000u ? 0x48000000u : 0x40020000u;

	return (unsigned)((base - origin) >> 10);
}

/* Warn when a pin already muxed out of plain input is configured
 * again: two board.dts nodes claiming the same pin is the usual
 * cause.  Legitimate re-takers exist (timer capture groups, the
 * shared SD-slot hosts), so the new claim wins -- this only makes
 * the overlap visible.  Plain-input configs claim nothing, so
 * peeking a claimed pin (the 'gpio get' debug path) stays silent. */
static void gpio_stm32_claim(const struct device *dev, unsigned pin)
{
	unsigned bi = gpio_stm32_bank_index(cfg_of(dev)->base);

	if (bi >= GPIO_STM32_NUM_BANKS)
		return;
	if (gpio_stm32_claims[bi] & (1u << pin))
		EAS_LOG_WRN(gpio, "%c%u re-muxed while claimed -- board.dts pin overlap?",
			    (char)('A' + bi), pin);
	gpio_stm32_claims[bi] |= 1u << pin;
}
#endif /* CONFIG_GPIO_STM32_CLAIM_CHECK */

/* ---------------- ops --------------------------------------------- */

static int gpio_stm32_config(const struct device *dev, unsigned pin, enum gpio_mode mode,
			     enum gpio_pull pull)
{
	if (pin >= GPIO_STM32_PINS_PER_PORT)
		return -EINVAL;
	if ((unsigned)pull > GPIO_PULL_DOWN)
		return -EINVAL;

#ifdef CONFIG_GPIO_STM32_CLAIM_CHECK
	if (mode != GPIO_DIR_INPUT)
		gpio_stm32_claim(dev, pin);
#endif

	/* Decode the mode into the MODER field plus, for alternate
	 * functions, the AF number in AFRL/AFRH.  GPIO_DIR_INPUT (0)
	 * and GPIO_DIR_OUTPUT (1) already carry the MODER encoding;
	 * GPIO_ALT(n) carries 8 + n. */
	unsigned moder_val;
	unsigned af = 0;

	if (mode == GPIO_DIR_INPUT) {
		moder_val = MODER_INPUT;
	} else if (mode == GPIO_DIR_OUTPUT) {
		moder_val = MODER_OUTPUT;
		wr(dev, REG_OTYPER, rd(dev, REG_OTYPER) & ~(1u << pin));
	} else if (mode == GPIO_DIR_ANALOG) {
		moder_val = MODER_ANALOG;
	} else if ((unsigned)mode >= GPIO_ALT_MODE_BASE &&
		   (unsigned)mode < GPIO_ALT_MODE_BASE + 16u) {
		moder_val = MODER_AF;
		af = (unsigned)mode - GPIO_ALT_MODE_BASE;

		unsigned reg = pin < 8u ? REG_AFRL : REG_AFRH;
		uint32_t shift = (pin % 8u) * 4u;

		uint32_t v = rd(dev, reg);

		v &= ~(0xFu << shift);
		v |= af << shift;
		wr(dev, reg, v);
	} else {
		return -EINVAL;
	}

	wr_pin_field(dev, REG_MODER, pin, moder_val);
	wr_pin_field(dev, REG_PUPDR, pin, (uint32_t)pull);

	return 0;
}

static int gpio_stm32_set_open_drain(const struct device *dev, unsigned pin, bool od)
{
	if (pin >= GPIO_STM32_PINS_PER_PORT)
		return -EINVAL;

	uint32_t v = rd(dev, REG_OTYPER);

	if (od)
		v |= 1u << pin;
	else
		v &= ~(1u << pin);
	wr(dev, REG_OTYPER, v);
	return 0;
}

static int gpio_stm32_set_speed(const struct device *dev, unsigned pin, enum gpio_speed speed)
{
	if (pin >= GPIO_STM32_PINS_PER_PORT)
		return -EINVAL;
	if ((unsigned)speed > GPIO_SPEED_VERY_HIGH)
		return -EINVAL;

	/* OSPEEDR carries the enum encoding verbatim (2 bits/pin). */
	wr_pin_field(dev, REG_OSPEEDR, pin, (uint32_t)speed);
	return 0;
}

static int gpio_stm32_set(const struct device *dev, unsigned pin, bool value)
{
	if (pin >= GPIO_STM32_PINS_PER_PORT)
		return -EINVAL;

	/* BSRR acts on the written bits only: set through bits 0-15,
	 * reset through bits 16-31 -- no read-modify-write, no race
	 * with an ISR touching another pin. */
	wr(dev, REG_BSRR, value ? (1u << pin) : (1u << (pin + 16u)));
	return 0;
}

static int gpio_stm32_get(const struct device *dev, unsigned pin)
{
	if (pin >= GPIO_STM32_PINS_PER_PORT)
		return -EINVAL;

	return (int)((rd(dev, REG_IDR) >> pin) & 1u);
}

static int gpio_stm32_reg_base(const struct device *dev, uintptr_t *base)
{
	*base = cfg_of(dev)->base;
	return 0;
}

/* ---------------- ops table --------------------------------------- */

const struct gpio_driver_ops gpio_stm32_driver_ops = {
	.config = gpio_stm32_config,
	.set_open_drain = gpio_stm32_set_open_drain,
	.set_speed = gpio_stm32_set_speed,
	.set = gpio_stm32_set,
	.get = gpio_stm32_get,
	.reg_base = gpio_stm32_reg_base,
};
