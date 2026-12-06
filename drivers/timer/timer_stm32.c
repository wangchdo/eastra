/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32 general-purpose timer driver (TIM2..5, TIM9)
 *
 * Register-level driver for the F4 general-purpose timers,
 * following the ALIENTEK general-timer experiments (BSP/TIMER/
 * gtim): update interrupts with the prescaler/reload pair chosen
 * by the driver for a requested microsecond period, PWM output
 * (mode 1, preload on) on devicetree-wired channels, pulse
 * measurement on the channel-1 pin in the experiment 9-3 single-channel
 * scheme (the ISR flips the capture polarity and pairs the edge
 * times into period + high level -- the slave-reset PWM-input
 * mode of the experiment 10-4 advanced-timer demo turned out not to
 * re-time the counter on this board's part), and external-clock
 * pulse counting (experiment 9-4).
 *
 * The counter's input clock is APBx times two (the RCC prescaler
 * convention: any PCLK divider above 1 doubles the timer clock --
 * 84 MHz for the APB1 timers on this board, 168 MHz on APB2), so
 * the devicetree carries clock-frequency explicitly.  The counter
 * width is per-instance too (counter-width; TIM2/TIM5 carry a
 * 32-bit counter): the prescaler math targets the instance's
 * reload span, so a wide counter keeps full resolution on
 * multi-second periods instead of spending it on the prescaler.
 *
 * One prescaler and one reload register are shared by the counter
 * and every compare channel: arming a microsecond period re-times
 * any PWM output, and pwm_set() rewrites the reload, so the two
 * groups trade the timing register.  Capture and counting go
 * further -- they re-time the whole counter for their own mode,
 * so the periodic and PWM groups must be restarted afterwards, and
 * while one of them is active the other groups return -EBUSY.
 * The update interrupt only fires when a callback is registered.
 *
 * The RCC gate (APB1 for TIM2..5, APB2 for TIM9) lives in the
 * board's clock bring-up, like every other peripheral clock.
 */

#include <errno.h>
#include <stddef.h>
#include <stdint.h>

#include <eas/config.h>
#include <eas/device.h>
#include <eas/drivers/hwtimer.h>
#include <eas/drivers/pinctrl.h>
#include <eas/drivers/stm32f4_rcc.h>
#include <eas/irq.h>
#include <sys_io.h>

#include "timer_stm32_prv.h"

/* ---------------- register map (RM0090, byte offsets) ------------- */

#define REG_CR1   0x000u /* control: CEN, ARPE                     */
#define REG_SMCR  0x008u /* slave mode: SMS, TS (capture trigger)  */
#define REG_DIER  0x00Cu /* interrupt enable: UIE, CCxIE           */
#define REG_SR    0x010u /* status: UIF, CCxIF                     */
#define REG_EGR   0x014u /* event generation: UG                   */
#define REG_CCMR1 0x018u /* ch1/2 compare mode: OCxM, OCxPE, CCxS  */
#define REG_CCMR2 0x01Cu /* ch3/4 compare mode                     */
#define REG_CCER  0x020u /* capture/compare enable: CCxE, CCxP     */
#define REG_CNT   0x024u /* counter                                */
#define REG_PSC   0x028u /* prescaler                              */
#define REG_ARR   0x02Cu /* auto-reload                            */
#define REG_CCR1  0x034u /* compare 1 (CCRx = CCR1 + 4 * (x - 1)) */

/* CR1 bits */
#define CR1_CEN (1u << 0) /* counter enable                        */

/* DIER / SR bits */
#define DIER_UIE   (1u << 0) /* update interrupt enable            */
#define DIER_CC1IE (1u << 1) /* capture/compare 1 interrupt enable */
#define SR_UIF     (1u << 0) /* update interrupt flag (write 0 to clear) */
#define SR_CC1IF   (1u << 1) /* capture/compare 1 flag             */
#define EGR_UG     (1u << 0) /* update generation                  */

/* CCMR input-capture select fields (capture group): CC1S = 01 maps
 * IC1 onto TI1 -- the one channel-1 pin is the capture input. */
#define CCMR_CC1S_TI1 (1u << 0)

#define CCER_CC1E (1u << 0) /* CCxE sits at 4 * (channel - 1)       */
#define CCER_CC1P (1u << 1) /* CCxP: capture polarity (1 = falling) */

/* SMCR: slave-mode selection.  Capture measures in the single-
 * channel scheme of the experiment 9-3 official experiment and needs no
 * slave mode; counting uses external clock mode 1 with TI1FP1 as
 * the trigger -- TI1FP1 becomes the counter clock itself. */
#define SMCR_TS_TI1FP1   (5u << 4)
#define SMCR_SMS_EXTCLK1 7u

#define TIM_MAX_CHANNEL 4u

/** Counter capacity of this instance: 16-bit by default, 32-bit on
 *  the TIM2/TIM5 generation (devicetree: counter-width). */
static inline uint32_t max_reload(const struct timer_stm32_config *cfg)
{
	return cfg->counter_bits >= 32u ? UINT32_MAX : 0xFFFFu;
}

/* ---------------- accessors --------------------------------------- */

static inline const struct timer_stm32_config *cfg_of(const struct device *dev)
{
	return (const struct timer_stm32_config *)dev->config;
}

static inline struct timer_stm32_data *data_of(const struct device *dev)
{
	return (struct timer_stm32_data *)dev->data;
}

static inline uint32_t rd(const struct device *dev, unsigned reg)
{
	return sys_read32(cfg_of(dev)->base + reg);
}

static inline void wr(const struct device *dev, unsigned reg, uint32_t value)
{
	sys_write32(cfg_of(dev)->base + reg, value);
}

/** The wired descriptor for @p channel, or NULL if the board does
 *  not bring it out. */
static const struct timer_stm32_channel *wired(const struct timer_stm32_config *cfg,
					       uint8_t channel)
{
	for (unsigned i = 0; i < cfg->num_channels; i++) {
		const struct timer_stm32_channel *c = &cfg->channels[i];

		if (c->channel == channel)
			return c;
	}
	return NULL;
}

/** Update-group ISR body: one flag, one consumer -- clear first,
 *  then dispatch, so a slow callback cannot lose the next expiry. */
static void update_irq_process(const struct device *dev)
{
	if ((rd(dev, REG_SR) & SR_UIF) == 0)
		return;
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_UIF);

	struct timer_stm32_data *data = data_of(dev);

	if (data->cb != NULL)
		data->cb(dev, data->user);
}

/** Capture-group ISR body, the experiment 9-3 single-channel scheme: IC1
 *  watches the channel-1 pin and the ISR flips its polarity between
 *  rising and falling.  A cycle therefore takes three edges -- the
 *  arming rising, the falling edge (high level = their distance)
 *  and the next rising (period = its distance to the previous
 *  rising) -- and each measurement is delivered once complete.
 *
 *  An update overflow with no edge since the previous one means the
 *  signal outruns the counter: stretch the range by doubling the
 *  prescaler (the experiment 10-4 trick), capped at the 16-bit limit -- a
 *  dead line just sits at the slowest rate.  Otherwise the overflow
 *  count extends the edge timestamps past the counter width
 *  (relevant on the 32-bit instances, where it basically never
 *  fires). */
static void capture_irq_process(const struct device *dev)
{
	struct timer_stm32_data *data = data_of(dev);
	const struct timer_stm32_config *cfg = cfg_of(dev);
	uint32_t sr = rd(dev, REG_SR);

	if ((sr & SR_UIF) != 0) {
		wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_UIF);

		if (!data->cap_saw_edge && data->cap_phase != 0u) {
			uint32_t psc = rd(dev, REG_PSC);

			if (psc < 65535u) {
				wr(dev, REG_PSC, 2u * psc + 1u); /* (psc+1) doubles */
				wr(dev, REG_EGR, EGR_UG);        /* load PSC, reset CNT */
				data->cap_phase = 0u;            /* resync on the next edge */
			}
			data->cap_ovf = 0u;
		} else {
			data->cap_ovf++;
		}
		data->cap_saw_edge = false;
		return;
	}

	if ((sr & SR_CC1IF) == 0)
		return;

	uint32_t ccr = rd(dev, REG_CCR1);

	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_CC1IF);
	data->cap_saw_edge = true;

	/* Edge time in timer input-clock ticks (64-bit: the counter
	 * span times the prescaler just overflows 32 bits). */
	uint64_t span = (uint64_t)max_reload(cfg) + 1u;
	uint64_t now = (uint64_t)data->cap_ovf * span + ccr;

	now *= (uint64_t)rd(dev, REG_PSC) + 1u;

	if (data->cap_phase == 0u) {
		/* Arming rising edge; flip polarity to catch the
		 * falling edge next. */
		data->cap_phase = 1u;
		data->cap_rise = now;
		wr(dev, REG_CCER, rd(dev, REG_CCER) | CCER_CC1P);
		return;
	}

	if (data->cap_phase == 1u) {
		/* Falling edge: the high level is complete. */
		data->cap_high = now > data->cap_rise ? (uint32_t)(now - data->cap_rise) : 0u;
		data->cap_got_fall = true;
		data->cap_phase = 2u;
		wr(dev, REG_CCER, rd(dev, REG_CCER) & ~CCER_CC1P);
		return;
	}

	/* Rising edge closing a full cycle. */
	uint64_t period = now - data->cap_rise;
	bool got_fall = data->cap_got_fall;
	uint32_t high = data->cap_high;

	data->cap_rise = now;
	data->cap_phase = 1u;
	data->cap_got_fall = false;
	wr(dev, REG_CCER, rd(dev, REG_CCER) | CCER_CC1P);

	/* No falling edge in between (stuck-high line): the stored
	 * high level is stale -- skip this cycle. */
	if (!got_fall || period == 0u)
		return;

	if ((uint64_t)high >= period)
		return; /* straddled a re-trigger -- drop it */

	if (data->cap_cb != NULL) {
		struct timer_capture cap = {
			.period = period > UINT32_MAX ? UINT32_MAX : (uint32_t)period,
			.high = high,
		};

		data->cap_cb(dev, &cap, data->cap_user);
	}
}

static void timer_irq(int irq, void *arg)
{
	const struct device *dev = arg;

	(void)irq;

	if (data_of(dev)->cap_active)
		capture_irq_process(dev);
	else
		update_irq_process(dev);
}

/* ---------------- ops --------------------------------------------- */

static int timer_stm32_start(const struct device *dev, uint32_t period_us)
{
	const struct timer_stm32_config *cfg = cfg_of(dev);
	struct timer_stm32_data *data = data_of(dev);

	if (period_us == 0u || cfg->clock_hz < 1000000u)
		return -EINVAL;
	if (data->cap_active || data->cnt_active)
		return -EBUSY; /* capture/counting owns the counter */

	/* Total prescaler-input ticks per requested period, then the
	 * smallest prescaler that fits the reload -- on the 32-bit
	 * instances (TIM2/TIM5) the prescaler stays 0 and the full
	 * resolution survives to multi-second periods. */
	uint64_t total = ((uint64_t)cfg->clock_hz / 1000000u) * period_us;

	if (total == 0u)
		return -EINVAL;

	uint64_t span = (uint64_t)max_reload(cfg) + 1u;
	uint32_t psc = (uint32_t)((total - 1u) / span);

	if (psc > 65535u)
		return -EINVAL; /* period longer than the timer can reach */

	uint32_t arr = (uint32_t)(total / (psc + 1u));

	if (arr == 0u)
		arr = 1u;

	wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_CEN);
	data->psc = (uint16_t)psc;
	wr(dev, REG_PSC, psc);
	wr(dev, REG_ARR, arr - 1u);
	wr(dev, REG_CNT, 0);
	wr(dev, REG_EGR, EGR_UG); /* load PSC/ARR now */
	/* UG sets UIF itself; drop it so the first interrupt marks
	 * a real full period instead of the reload. */
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_UIF);

	if (data->cb != NULL)
		wr(dev, REG_DIER, rd(dev, REG_DIER) | DIER_UIE);
	else
		wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_UIE);

	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_CEN);
	return 0;
}

static int timer_stm32_stop(const struct device *dev)
{
	wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_CEN);
	wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_UIE);
	return 0;
}

static uint32_t timer_stm32_count_get(const struct device *dev)
{
	return rd(dev, REG_CNT);
}

static int timer_stm32_callback_set(const struct device *dev, timer_callback_t cb, void *user)
{
	struct timer_stm32_data *data = data_of(dev);

	data->cb = cb;
	data->user = user;

	/* Registering a callback never arms the interrupt by itself:
	 * CEN alone does not mean the periodic timing is what is
	 * programmed -- a PWM or counting session may own the counter
	 * with a fast period, and enabling UIE here would storm the
	 * update IRQ until timer_start() re-times it.  timer_start()
	 * arms UIE for the new callback; a NULL callback masks it. */
	if (cb == NULL)
		wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_UIE);
	return 0;
}

static int timer_stm32_pwm_set(const struct device *dev, uint8_t channel, uint32_t period,
			       uint32_t pulse)
{
	const struct timer_stm32_config *cfg = cfg_of(dev);
	struct timer_stm32_data *data = data_of(dev);
	const struct timer_stm32_channel *wired_ch =
		(channel >= 1u && channel <= TIM_MAX_CHANNEL) ? wired(cfg, channel) : NULL;

	if (wired_ch == NULL || cfg->pins == NULL)
		return -EINVAL;
	if (period < 2u || period > max_reload(cfg) || pulse > period)
		return -EINVAL;
	if (data->cap_active || data->cnt_active)
		return -EBUSY; /* capture/counting owns the counter */

	/* Re-assert the channel pads (the group's default state):
	 * something else may have re-muxed one since boot (on the
	 * Explorer, 'blink' claims PF9/LED0 as GPIO) -- the compare
	 * then drives nothing and the pin floats.  Last command wins
	 * the pin. */
	{
		int rc = pinctrl_apply(cfg->pins);

		if (rc != 0)
			return rc;
	}

	/* Compare-mode registers come in pairs: ch1/2 in CCMR1,
	 * ch3/4 in CCMR2, each channel owning one 8-bit half.  The
	 * half is rewritten wholesale (CCxS = output, OCxPE =
	 * preload, OCxM = PWM1), which also undoes any input-capture
	 * select a capture session left behind. */
	unsigned pair = (channel <= 2u) ? 0u : 1u;
	unsigned half = (channel - 1u) % 2u;
	/* Active level per the devicetree: an active-low sink (LED0)
	 * sets polarity-low, so a larger pct means brighter. */
	uint32_t ccp = wired_ch->polarity_low ? CCER_CC1P : 0u;
	uint32_t ccxe = (CCER_CC1E | ccp) << (4u * (channel - 1u));
	uint32_t half_mask = 0xFFu << (8u * half);
	/* CCxS = output, OCxPE = preload, OCxM = PWM1.  Getting the
	 * low bits wrong silently re-maps the channel to an input
	 * trigger and the compare never drives the pin. */
	uint32_t half_pwm = 0x68u << (8u * half);

	/* The channel must be DISABLED while its compare register is
	 * written: this board's STM32-compatible part silently drops
	 * CCRx writes while CCxE is set (found on hardware -- the
	 * compare then freezes and the pin sticks at one level).  The
	 * official HAL encodes the same ordering (ConfigChannel
	 * writes the pulse before Start enables the channel). */
	wr(dev, REG_CCER, rd(dev, REG_CCER) & ~ccxe);

	uint32_t ccmr = rd(dev, pair != 0u ? REG_CCMR2 : REG_CCMR1);

	ccmr = (ccmr & ~half_mask) | half_pwm;
	wr(dev, pair != 0u ? REG_CCMR2 : REG_CCMR1, ccmr);
	wr(dev, REG_CCR1 + 4u * (channel - 1u), pulse);
	wr(dev, REG_CCER, rd(dev, REG_CCER) | ccxe);

	/* The prescaler is shared with the counting group: PWM runs
	 * it at zero so the requested ticks are input-clock ticks
	 * (what callers compute from timer_freq_get()) -- a stale
	 * prescaler left over from a periodic arming would silently
	 * scale the output frequency down. */
	data->psc = 0;
	wr(dev, REG_PSC, 0);
	wr(dev, REG_ARR, period - 1u);
	wr(dev, REG_EGR, EGR_UG);
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_UIF);
	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_CEN);
	return 0;
}

/* ---------------- capture group (experiment 9-3 / 10-4) -------------------- */

/** Flag set covering every capture-group interrupt/status bit. */
#define SR_CAP_FLAGS   (SR_UIF | SR_CC1IF)
#define DIER_CAP_FLAGS (DIER_UIE | DIER_CC1IE)

static uint32_t timer_stm32_freq_get(const struct device *dev)
{
	return cfg_of(dev)->clock_hz;
}

static int timer_stm32_capture_start(const struct device *dev, timer_capture_cb_t cb, void *user)
{
	const struct timer_stm32_config *cfg = cfg_of(dev);
	struct timer_stm32_data *data = data_of(dev);
	const struct timer_stm32_channel *pin = wired(cfg, 1u);

	if (pin == NULL || cb == NULL || cfg->pins == NULL)
		return -EINVAL; /* capture rides the wired channel-1 pad */
	if (data->cnt_active)
		return -EBUSY; /* pulse counting owns the counter */

	/* Capture re-times the whole counter -- the shared-register
	 * trade documented in the header: restart the periodic or
	 * PWM groups afterwards if they were running. */
	wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_CEN);
	wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_CAP_FLAGS);

	/* The input arrives on the channel-1 pad, switched to the
	 * group's "input" state: AF muxed like the official
	 * experiments (on this board's STM32-compatible part the
	 * timer input path only sees the pad with MODER = AF) and
	 * pulled down, high only while the button is pressed. */
	int rc = pinctrl_apply_state(cfg->pins, "input");

	if (rc != 0)
		return rc;

	/* IC1 watches the channel-1 pin, rising edge first; the ISR
	 * flips CC1P to catch the falling edge and back (the
	 * experiment 9-3 scheme).  No slave mode: this board's part turns
	 * out not to re-time the counter in reset mode. */
	wr(dev, REG_CCMR1, CCMR_CC1S_TI1);
	wr(dev, REG_CCER, CCER_CC1E);
	wr(dev, REG_SMCR, 0);

	/* Full-range counter at maximum resolution; the ISR doubles
	 * the prescaler when a signal outruns the counter (never on
	 * the 32-bit instances in practice). */
	data->cap_phase = 0u;
	data->cap_got_fall = false;
	data->cap_saw_edge = false;
	data->cap_ovf = 0u;
	data->cap_active = true;
	wr(dev, REG_PSC, 0);
	wr(dev, REG_ARR, max_reload(cfg));
	wr(dev, REG_CNT, 0);
	wr(dev, REG_EGR, EGR_UG);
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_CAP_FLAGS);

	data->cap_cb = cb;
	data->cap_user = user;
	wr(dev, REG_DIER, rd(dev, REG_DIER) | DIER_CAP_FLAGS);
	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_CEN);
	return 0;
}

static int timer_stm32_capture_stop(const struct device *dev)
{
	struct timer_stm32_data *data = data_of(dev);
	const struct timer_stm32_channel *pin;

	if (!data->cap_active)
		return 0;

	data->cap_active = false;
	wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_CEN);
	wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_CAP_FLAGS);
	wr(dev, REG_SMCR, 0); /* disconnect the slave trigger */
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_CAP_FLAGS);

	/* Hand the channel-1 pad back to the group's default state
	 * (what the PWM group wired it for). */
	pin = wired(cfg_of(dev), 1u);
	if (pin != NULL)
		pinctrl_apply(cfg_of(dev)->pins);
	return 0;
}

/* ---------------- counting group (experiment 9-4) -------------------------- */

static int timer_stm32_count_start(const struct device *dev)
{
	const struct timer_stm32_config *cfg = cfg_of(dev);
	struct timer_stm32_data *data = data_of(dev);
	const struct timer_stm32_channel *pin = wired(cfg, 1u);

	if (pin == NULL || cfg->pins == NULL)
		return -EINVAL; /* counting rides the wired channel-1 pad */
	if (data->cap_active)
		return -EBUSY; /* capture owns the counter */

	/* Counting owns the whole counter -- the shared-register
	 * trade documented in the header: restart the periodic or
	 * PWM groups afterwards if they were running.  The update
	 * interrupt stays masked: the counter just wraps. */
	wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_CEN);
	wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_CAP_FLAGS);

	/* The pulses arrive on the channel-1 pad, switched to the
	 * group's "input" state like the capture session above. */
	int rc = pinctrl_apply_state(cfg->pins, "input");

	if (rc != 0)
		return rc;

	/* External clock mode 1 with TI1FP1 as the trigger: every
	 * rising edge on the pin is one counter tick (PSC = 0, no
	 * input filter -- every edge counts, button bounce included,
	 * exactly like the official experiment). */
	wr(dev, REG_CCMR1, CCMR_CC1S_TI1);
	wr(dev, REG_CCER, CCER_CC1E);
	wr(dev, REG_SMCR, SMCR_TS_TI1FP1 | SMCR_SMS_EXTCLK1);

	data->cnt_active = true;
	wr(dev, REG_PSC, 0);
	wr(dev, REG_ARR, max_reload(cfg));
	wr(dev, REG_CNT, 0);
	wr(dev, REG_EGR, EGR_UG);
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_UIF);
	wr(dev, REG_CR1, rd(dev, REG_CR1) | CR1_CEN);
	return 0;
}

static int timer_stm32_count_stop(const struct device *dev)
{
	struct timer_stm32_data *data = data_of(dev);
	const struct timer_stm32_channel *pin;

	if (!data->cnt_active)
		return 0;

	data->cnt_active = false;
	wr(dev, REG_CR1, rd(dev, REG_CR1) & ~CR1_CEN);
	wr(dev, REG_DIER, rd(dev, REG_DIER) & ~DIER_CAP_FLAGS);
	wr(dev, REG_SMCR, 0); /* disconnect the external clock */
	wr(dev, REG_SR, rd(dev, REG_SR) & ~SR_UIF);

	/* Hand the channel-1 pad back to the group's default state
	 * (what the PWM group wired it for). */
	pin = wired(cfg_of(dev), 1u);
	if (pin != NULL)
		pinctrl_apply(cfg_of(dev)->pins);
	return 0;
}

static int timer_stm32_count_reset(const struct device *dev)
{
	if (!data_of(dev)->cnt_active)
		return -EINVAL;

	wr(dev, REG_CNT, 0);
	return 0;
}

const struct timer_driver_ops timer_stm32_driver_ops = {
	.start = timer_stm32_start,
	.stop = timer_stm32_stop,
	.count_get = timer_stm32_count_get,
	.callback_set = timer_stm32_callback_set,
	.freq_get = timer_stm32_freq_get,
	.count_start = timer_stm32_count_start,
	.count_stop = timer_stm32_count_stop,
	.count_reset = timer_stm32_count_reset,
	.pwm_set = timer_stm32_pwm_set,
	.capture_start = timer_stm32_capture_start,
	.capture_stop = timer_stm32_capture_stop,
};

/* ---------------- init --------------------------------------------- */

int timer_stm32_device_init(struct device *dev)
{
	const struct timer_stm32_config *cfg = (const struct timer_stm32_config *)dev->config;

	if (dev == NULL || cfg == NULL || cfg->base == 0 || cfg->clock_hz == 0)
		return -EINVAL;
	if (cfg->counter_bits != 16u && cfg->counter_bits != 32u)
		return -EINVAL;

	/* Own RCC gate, straight from the DT reg base. */
	{
		int rc = stm32f4_rcc_enable((uint32_t)cfg->base);

		if (rc != 0)
			return rc;
	}

	if (dev->state == EAS_DEVICE_STATE_READY)
		return 0;

	/* Counter stopped, prescaler 0, no interrupts, no slave mode. */
	wr(dev, REG_CR1, 0);
	wr(dev, REG_SMCR, 0);
	wr(dev, REG_DIER, 0);
	wr(dev, REG_PSC, 0);
	data_of(dev)->psc = 0;

	/* Channel numbers only: the pads were muxed by the board's
	 * early pinctrl pass (the timN_pins groups). */
	for (unsigned i = 0; i < cfg->num_channels; i++) {
		unsigned ch = cfg->channels[i].channel;

		if (ch == 0u || ch > TIM_MAX_CHANNEL)
			return -EINVAL;
	}

	if (cfg->irq != 0u) {
		int rc = eas_irq_connect(cfg->irq, 1, timer_irq, dev);

		if (rc != 0)
			return rc;
	}

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}
