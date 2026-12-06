/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 general-purpose timer driver-private declarations
 */

#ifndef EAS_DRIVERS_TIMER_STM32_PRV_H
#define EAS_DRIVERS_TIMER_STM32_PRV_H

#include <stdbool.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/hwtimer.h>
#include <eas/drivers/pinctrl.h>

#ifdef __cplusplus
extern "C" {
#endif

/** One wired-up channel: which compare channel, which active level
 *  (the pad lives in the timer's pinctrl group). */
struct timer_stm32_channel {
	uint8_t channel; /**< Compare channel (1..4) */
	/** PWM active level (1 = low, e.g. an active-low LED; default
	 *  active-high). */
	uint8_t polarity_low;
};

/** Immutable per-instance descriptor. */
struct timer_stm32_config {
	uintptr_t base;       /**< TIM block base (TIM3: 0x40000400) */
	unsigned int irq;     /**< Update/overflow IRQ (0 = none)    */
	uint32_t clock_hz;    /**< Timer input clock (APBx times 2)  */
	uint8_t counter_bits; /**< Counter width in bits (16 or 32)  */
	const struct timer_stm32_channel *channels;
	uint8_t num_channels;

	/* Pin group (pinctrl-0): the default state muxes the channel
	 * pads, the "input" state re-times them with a pull-down for
	 * capture/counting.  NULL: no pads wired -- the output and
	 * capture/count groups reject their sessions. */
	const struct pinctrl_group *pins;
};

/** Runtime state. */
struct timer_stm32_data {
	timer_callback_t cb; /**< Update-interval callback          */
	void *user;          /**< Callback user pointer             */
	uint16_t psc;        /**< Live prescaler, shared by all     */

	timer_capture_cb_t cap_cb;  /**< Capture-measurement callback      */
	void *cap_user;             /**< Capture callback user pointer     */
	volatile bool cap_active;   /**< Capture group owns the counter    */
	volatile uint8_t cap_phase; /**< Edge state: 0 arm, 1 fall, 2 rise */
	volatile bool cap_got_fall; /**< High level measured this cycle    */
	volatile bool cap_saw_edge; /**< An edge since the last overflow   */
	volatile uint32_t cap_ovf;  /**< Counter overflows since arming    */
	uint64_t cap_rise;          /**< Last rising edge, in ticks        */
	uint32_t cap_high;          /**< Last high level, in ticks         */
	volatile bool cnt_active;   /**< Counting group owns the counter   */
};

/** Driver ops table; instances reference it from device.api. */
extern const struct timer_driver_ops timer_stm32_driver_ops;

/** Uniform device.init hook: channel validation and IRQ wiring
 *  (the pads were muxed by the board's early pinctrl pass; the
 *  RCC APB1 gate lives in the board's clock bring-up). */
int timer_stm32_device_init(struct device *dev);

/**
 * @brief Declare one STM32 timer instance.
 */
#define TIMER_STM32_DEVICE_DEFINE(node, dev_name, ...)                     \
	static const struct timer_stm32_config node##_cfg = {__VA_ARGS__}; \
	static struct timer_stm32_data node##_data;                        \
	struct device node = {                                             \
		.name = (dev_name),                                        \
		.api = &timer_stm32_driver_ops,                            \
		.config = &node##_cfg,                                     \
		.data = &node##_data,                                      \
		.init = timer_stm32_device_init,                           \
	}

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_TIMER_STM32_PRV_H */
