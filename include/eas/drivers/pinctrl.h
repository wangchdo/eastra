/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Devicetree pin groups (pinctrl)
 *
 * A pin group is the DT description of every pad one peripheral
 * needs muxed: a "st,stm32-pinctrl" node with one child per signal
 * (bank/pin, with af or analog plus optional pull and speed),
 * rendered by drivers/pinctrl/pinctrl_stm32.dt.jinja2 into a const
 * @c struct pinctrl_group; the group name documents which
 * peripheral it feeds.  The board's earliest bring-up applies every
 * group at once (pinctrl_apply_all(), the AUTOSAR Port_Init
 * shape), so most drivers are pin-blind and carry no pin data at
 * all -- the pull/speed policy lives in the board description
 * where it belongs.  A peripheral whose pads have a lifecycle
 * beyond boot (ordering contracts, pads shared or re-timed at
 * runtime) marks itself with pinctrl-0 = <&label>: its driver
 * applies the group's states itself -- the Port_SetPinMode role.
 *
 * A group carries one or more named states, each a full pin list:
 * the common single-state group has just "default", while a
 * peripheral whose pads change configuration at runtime declares
 * siblings (the timer groups' "input" state re-times the channel
 * pad with a pull-down for capture/counting -- Linux encodes the
 * same thing as sleep/idle states).  pinctrl_apply() applies the
 * default state; pinctrl_apply_state() picks one by name.
 *
 * The generator fails the build (#error in the rendered file) when
 * two groups claim the same (bank, pin) pair -- the same pad in
 * several states of one group is the point of states, the same pad
 * in two groups is a board.dts bug.  Runtime-only pin sharers
 * (bit-banged drivers driving plain GPIO) keep their own
 * configuration and do not join groups.
 *
 * Pin children default their af, pull, speed and analog from the
 * enclosing state (or the group itself in the single-state form)
 * -- the FSMC group covers its forty pins with af = <12>;
 * pull = <1>; -- and an unlisted speed leaves the pin at the
 * controller reset slew rate.
 *
 * Wide-AF controllers only (STM32 F4/L4): the af number feeds
 * GPIO_ALT(n) in the implementation.  Other controller families
 * pass their raw function selects straight to gpio_config().
 *
 * Layering (deliberate, keep it): this header is the interface --
 * the pin data model and the entry points -- and depends on
 * nothing but @c struct device.  Backends live next to their DT
 * bindings under drivers/pinctrl/: the STM32 one (pinctrl_stm32.c)
 * rides the gpio driver API for the register writes, so every
 * STM32 mux path funnels through gpio_config(), the single choke
 * point where validation and the CONFIG_GPIO_STM32_CLAIM_CHECK
 * overlap detection live.  A family whose pin control does not
 * ride a gpio driver ships a different backend (and, if needed, a
 * different pin encoding) beside its own binding.
 */

#ifndef EAS_DRIVERS_PINCTRL_H
#define EAS_DRIVERS_PINCTRL_H

#include <eas/device.h>

#ifdef __cplusplus
extern "C" {
#endif

/** Speed value that leaves the pin at the controller reset slew rate. */
#define PINCTRL_SPEED_KEEP 0u

/** One signal pad from a DT pin-group child. */
struct pinctrl_pin {
	/** GPIO bank device. */
	const struct device *bank;
	/** Pin number. */
	uint8_t pin;
	/** Alternate function select (0..15; unused when the pad is
	 *  analog). */
	uint8_t af;
	/** Pull: 0 none, 1 up, 2 down (the enum gpio_pull encoding). */
	uint8_t pull;
	/** PINCTRL_SPEED_KEEP (0, the field default) keeps the reset
	 *  slew rate; otherwise one above the enum gpio_speed value
	 *  (LOW=1..VHIGH=4). */
	uint8_t speed;
	/** 1: switch the pad to analog mode (ADC/DAC) instead of an
	 *  af. */
	uint8_t analog;
};

/** One named state of a DT pin-group node: a pin list. */
struct pinctrl_state {
	const char *name;               /**< State name ("default", ...) */
	const struct pinctrl_pin *pins; /**< The state's pads            */
	uint8_t num_pins;               /**< Their count                 */
};

/** One DT pin group ("st,stm32-pinctrl" node); DT-generated.  The
 *  common single-state group carries exactly "default". */
struct pinctrl_group {
	const struct pinctrl_state *states; /**< States, "default" first */
	uint8_t num_states;                 /**< Their count             */
};

/**
 * @brief Apply a pin group's default state: mux every pin to its
 * af (or analog) with its pull, and set the slew rate where the
 * state asks for one.
 *
 * @param group The peripheral's DT pin group (pinctrl-0), or NULL
 *              when it has none -- the board muxes the pins itself
 *              and this is a no-op.
 *
 * @return 0 on success, @c -EINVAL on a bad entry (NULL bank, af
 *         above 15), else the failing pin's gpio_config() errno.
 */
int pinctrl_apply(const struct pinctrl_group *group);

/**
 * @brief Apply one named state of a pin group -- the runtime
 * re-take (the Port_SetPinMode role): the timer driver switches
 * its channel pad between the default state and the pull-down
 * "input" state as capture/counting sessions come and go.
 *
 * @param group The peripheral's DT pin group; NULL is a no-op.
 * @param state State name, e.g. "default".
 *
 * @return 0 on success, @c -ENOENT when the group has no state of
 *         that name, else the state's first failing pin errno.
 */
int pinctrl_apply_state(const struct pinctrl_group *group, const char *state);

/**
 * @brief Apply every generated pin group's default state, once.
 *
 * The AUTOSAR Port_Init shape: the board calls this in its
 * earliest bring-up (before dt_init_early()), one deterministic
 * pass muxing every pad the board description claims -- devices
 * then init with their pins already set and their drivers stay
 * pin-blind.  Defined by the enabled backend's generated group
 * set; a board without pin groups has neither caller nor
 * definition.  Drivers that own pin timing (ethernet RMII
 * ordering) or share pads at runtime (the SD-slot hosts, the timer
 * state switches) keep applying their own groups.
 *
 * @return 0 on success, else the first failing group's errno.
 */
int pinctrl_apply_all(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_DRIVERS_PINCTRL_H */
