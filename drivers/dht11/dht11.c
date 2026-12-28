/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief DHT11 digital temperature/humidity sensor (single-wire)
 *
 * Protocol: host pulls the line low >= 18 ms, releases it, and the
 * sensor answers with an 80 us low + 80 us high preamble followed
 * by 40 bits -- each bit starts with a 50 us low and encodes its
 * value in the high pulse width (26-28 us = 0, 70 us = 1).
 * Payload: humidity int/dec, temperature int/dec, checksum.
 *
 * Bit edges are measured with the Cortex-M4 DWT cycle counter
 * (168 MHz HCLK on this board), which keeps the driver free of
 * architecture-specific delay helpers beyond the DWT registers.
 */

#include <eas/config.h>
#include <eas/drivers/dht11.h>
#include <eas/drivers/gpio.h>
#include <eas/thread.h>

#include <errno.h>

/* DWT cycle counter registers (Cortex-M3/M4 core debug block). */
#define DWT_CTRL     (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT   (*(volatile uint32_t *)0xE0001004u)
#define DEMCR        (*(volatile uint32_t *)0xE000EDFCu)
#define DEMCR_TRCENA (1u << 24)

static const struct device *g_gpio;
static unsigned int g_pin;

/* Cycles per microsecond: CONFIG_ARM_SYSTICK_HZ carries the HCLK
 * the tick is derived from (168 MHz on this board). */
#define CYC_PER_US (CONFIG_ARM_SYSTICK_HZ / 1000000u)

static void dwt_enable(void)
{
	DEMCR |= DEMCR_TRCENA;
	DWT_CYCCNT = 0;
	DWT_CTRL |= 1u;
}

static void delay_us(unsigned int us)
{
	uint32_t start = DWT_CYCCNT;

	while ((DWT_CYCCNT - start) < us * CYC_PER_US)
		;
}

/* Wait while the line equals @p level; false on timeout (~100 us). */
static bool wait_edge(bool level)
{
	uint32_t start = DWT_CYCCNT;

	while (gpio_get(g_gpio, g_pin) == level)
		if ((DWT_CYCCNT - start) > 100u * CYC_PER_US)
			return false;
	return true;
}

static void dq_out(bool level)
{
	gpio_set(g_gpio, g_pin, level);
}

int dht11_init(const struct device *gpio_dev, unsigned int pin)
{
	if (gpio_dev == NULL)
		return -EINVAL;
	g_gpio = gpio_dev;
	g_pin = pin;

	dwt_enable();

	/* Idle state: released high (the board wires a pull-up). */
	gpio_config(gpio_dev, pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	dq_out(true);
	return 0;
}

int dht11_read(uint16_t *humidity_x10, uint16_t *temp_x10)
{
	uint8_t data[5] = {0, 0, 0, 0, 0};

	/* Start: host pulls low >= 18 ms, then releases. */
	gpio_config(g_gpio, g_pin, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	dq_out(false);
	eas_thread_sleep(20);
	gpio_config(g_gpio, g_pin, GPIO_DIR_INPUT, GPIO_PULL_NONE);

	/* Sensor preamble: 80 us low, then 80 us high. */
	if (!wait_edge(false))
		return -1;
	if (!wait_edge(true))
		return -1;

	/* 40 bits: 50 us low start, then the high pulse encodes the
	 * bit (26-28 us = 0, 70 us = 1). */
	for (unsigned int bit = 0; bit < 40u; bit++) {
		if (!wait_edge(false))
			return -1;
		if (!wait_edge(true))
			return -1;
		delay_us(40);

		data[bit / 8u] <<= 1;
		if (gpio_get(g_gpio, g_pin))
			data[bit / 8u] |= 1u;
	}

	if (((data[0] + data[1] + data[2] + data[3]) & 0xffu) != data[4])
		return -1;

	/* Integer + decimal byte (one digit) -> x10, as documented.
	 * The DHT11's decimal bytes read 0. */
	*humidity_x10 = (uint16_t)(data[0] * 10u + data[1]);
	*temp_x10 = (uint16_t)(data[2] * 10u + data[3]);
	return 0;
}
