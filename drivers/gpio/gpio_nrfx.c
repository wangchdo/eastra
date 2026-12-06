/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF GPIO controller driver
 *
 * A small, self-contained driver for one nRF GPIO port (P0/P1,
 * 32 + 16 pins on the nRF5340) that plugs into the generic
 * @ref gpio_driver_ops abstraction defined in
 * @c <eas/drivers/gpio.h>.
 *
 * Register walkthrough (nRF5340 PS 6.12; every register is 32-bit,
 * byte offsets from the port base -- P0 at 0x50842500, P1 at
 * 0x50842800):
 *
 *   OUT      0x004  output level, one bit per pin.
 *   OUTSET   0x008  atomic set.
 *   OUTCLR   0x00C  atomic clear.
 *   IN       0x010  sampled level of pins whose input buffer is
 *                   connected.
 *   DIRSET   0x018  atomic direction-to-output.
 *   DIRCLR   0x01C  atomic direction-to-input.
 *   PIN_CNF  0x200 + 4 * pin  per-pin configuration:
 *     bit 0        DIR        0 input, 1 output
 *     bit 1        INPUT      0 connect input buffer, 1 disconnect
 *     bits 2..3    PULL       0 none, 1 pull-down, 3 pull-up
 *     bits 8..10   DRIVE      0 standard, 4 D0S1 (open-drain 0),
 *                             6 S0D1 (open-drain 1)
 *     bits 16..17  SENSE      wake/event sensing (not used here)
 *
 * Configuration policy: there is no alternate-function mux on this
 * controller -- peripherals claim pins through their own PSEL
 * routing (see the UARTE driver), so GPIO_ALT(n) is rejected and
 * "analog" maps to the closest hardware state (input buffer
 * disconnected).  Interrupts are not wired through this driver:
 * pin events belong to the separate GPIOTE blocks, and the console
 * bring-up only needs level input/output.
 */

#include <errno.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/gpio.h>
#include <sys_io.h>

#include "gpio_nrfx_prv.h"

/* ---------------- register map (byte offsets) ---------------- */

#define REG_OUT     0x004u /* output level                              */
#define REG_OUTSET  0x008u /* atomic set                                */
#define REG_OUTCLR  0x00Cu /* atomic clear                              */
#define REG_IN      0x010u /* sampled levels (input buffer connected)   */
#define REG_DIRSET  0x018u /* atomic direction-to-output                */
#define REG_DIRCLR  0x01Cu /* atomic direction-to-input                 */
#define REG_PIN_CNF 0x200u /* per-pin config, 32-bit per pin           */

/* PIN_CNF encodings. */
#define PIN_CNF_DIR          (1u << 0)
#define PIN_CNF_INPUT_BUFFER (1u << 1)
#define PIN_CNF_PULL_DOWN    (1u << 2)
#define PIN_CNF_PULL_UP      (3u << 2)
#define PIN_CNF_DRIVE_POS    8u
#define PIN_CNF_DRIVE_STD    0u
#define PIN_CNF_DRIVE_D0S1   4u /* open-drain, standard '1'        */
#define PIN_CNF_DRIVE_S0D1   6u /* standard '0', open-drain '1'    */

/* ---------------- accessors --------------------------------------- */

static inline const struct gpio_nrfx_config *cfg_of(const struct device *dev)
{
	return (const struct gpio_nrfx_config *)dev->config;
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

static int gpio_nrfx_config(const struct device *dev, unsigned pin, enum gpio_mode mode,
			    enum gpio_pull pull)
{
	const struct gpio_nrfx_config *cfg = cfg_of(dev);
	uint32_t cnf;

	if (pin >= cfg->npins)
		return -EINVAL;
	if ((unsigned)pull > GPIO_PULL_DOWN)
		return -EINVAL;

	switch (mode) {
		case GPIO_DIR_INPUT:
			/* Input with the buffer connected. */
			cnf = 0;
			break;
		case GPIO_DIR_OUTPUT:
			/* Output, input buffer disconnected (the nRF
			 * convention for driven pins). */
			cnf = PIN_CNF_DIR | PIN_CNF_INPUT_BUFFER;
			wr(dev, REG_DIRSET, 1u << pin);
			break;
		case GPIO_DIR_ANALOG:
			/* Closest hardware state: both directions idle,
			 * input buffer disconnected so a floating pad does
			 * not toggle the IN register. */
			cnf = PIN_CNF_INPUT_BUFFER;
			wr(dev, REG_DIRCLR, 1u << pin);
			break;
		default:
			/* GPIO_ALT(n) has no meaning here: the alternate
			 * functions are reached through the peripherals'
			 * PSEL routing, not the GPIO controller. */
			return -EINVAL;
	}

	switch (pull) {
		case GPIO_PULL_UP:
			cnf |= PIN_CNF_PULL_UP;
			break;
		case GPIO_PULL_DOWN:
			cnf |= PIN_CNF_PULL_DOWN;
			break;
		default:
			break;
	}

	wr(dev, REG_PIN_CNF + 4u * pin, cnf);
	return 0;
}

static int gpio_nrfx_set_open_drain(const struct device *dev, unsigned pin, bool od)
{
	const struct gpio_nrfx_config *cfg = cfg_of(dev);
	uintptr_t addr = cfg_of(dev)->base + REG_PIN_CNF + 4u * pin;
	uint32_t cnf;

	if (pin >= cfg->npins)
		return -EINVAL;

	cnf = sys_read32(addr);
	cnf &= ~(0x7u << PIN_CNF_DRIVE_POS);
	cnf |= (od ? PIN_CNF_DRIVE_D0S1 : PIN_CNF_DRIVE_STD) << PIN_CNF_DRIVE_POS;
	sys_write32(addr, cnf);
	return 0;
}

static int gpio_nrfx_set(const struct device *dev, unsigned pin, bool value)
{
	if (pin >= cfg_of(dev)->npins)
		return -EINVAL;

	/* The SET/CLR registers act on the written bits only -- no
	 * read-modify-write, no race with an ISR touching another
	 * pin. */
	wr(dev, value ? REG_OUTSET : REG_OUTCLR, 1u << pin);
	return 0;
}

static int gpio_nrfx_get(const struct device *dev, unsigned pin)
{
	if (pin >= cfg_of(dev)->npins)
		return -EINVAL;

	return (int)((rd(dev, REG_IN) >> pin) & 1u);
}

/* ---------------- ops table --------------------------------------- */

const struct gpio_driver_ops gpio_nrfx_driver_ops = {
	.config = gpio_nrfx_config,
	.set_open_drain = gpio_nrfx_set_open_drain,
	/* No per-pin slew field on this controller. */
	.set_speed = NULL,
	.set = gpio_nrfx_set,
	.get = gpio_nrfx_get,
};
