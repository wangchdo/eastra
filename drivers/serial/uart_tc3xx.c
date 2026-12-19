/* SPDX-License-Identifier: Apache-2.0
 * ASCLIN setup adapted from EWYan/zephyr tc3xx_porting (46820714cdfd).
 */
#include <stdint.h>
#include <eas/arch.h>
#include "uart_tc3xx_prv.h"
#include "tc3xx_soc.h"
#define BIT(n)           (1u << (n))
#define MAX(a, b)        ((a) > (b) ? (a) : (b))
#define CLAMP(x, lo, hi) ((x) < (lo) ? (lo) : ((x) > (hi) ? (hi) : (x)))

#define ASCLIN_CLC        0x00u
#define ASCLIN_IOCR       0x04u
#define ASCLIN_TXFIFOCON  0x0Cu
#define ASCLIN_RXFIFOCON  0x10u
#define ASCLIN_BITCON     0x14u
#define ASCLIN_FRAMECON   0x18u
#define ASCLIN_DATCON     0x1Cu
#define ASCLIN_BRG        0x20u
#define ASCLIN_BRD        0x24u
#define ASCLIN_FLAGS      0x34u
#define ASCLIN_FLAGSCLEAR 0x3Cu
#define ASCLIN_TXDATA     0x44u
#define ASCLIN_RXDATA     0x48u
#define ASCLIN_CSR        0x4Cu

#define ASCLIN_CLC_DISR                  BIT(0)
#define ASCLIN_CLC_DISS                  BIT(1)
#define ASCLIN_CSR_CLKSEL_NONE           0U
#define ASCLIN_CSR_CLKSEL_FAST           2U
#define ASCLIN_IOCR_ALTI_A               0U
#define ASCLIN_TXFIFOCON_FLUSH           BIT(0)
#define ASCLIN_TXFIFOCON_ENO             BIT(1)
#define ASCLIN_TXFIFOCON_INW_1           (1U << 6)
#define ASCLIN_TXFIFOCON_FILL_MASK       (0x1FU << 16)
#define ASCLIN_RXFIFOCON_FLUSH           BIT(0)
#define ASCLIN_RXFIFOCON_ENI             BIT(1)
#define ASCLIN_RXFIFOCON_OUTW_1          (1U << 6)
#define ASCLIN_RXFIFOCON_FILL_MASK       (0x1FU << 16)
#define ASCLIN_BITCON_PRESCALER_SHIFT    0U
#define ASCLIN_BITCON_OVERSAMPLING_SHIFT 16U
#define ASCLIN_BITCON_SAMPLEPOINT_SHIFT  24U
#define ASCLIN_BITCON_SM                 BIT(31)
#define ASCLIN_BRG_DENOMINATOR_SHIFT     0U
#define ASCLIN_BRG_NUMERATOR_SHIFT       16U
#define ASCLIN_FRAMECON_STOP_1           (1U << 9)
#define ASCLIN_FRAMECON_MODE_ASC         (1U << 16)
#define ASCLIN_DATCON_DATLEN_8           7U
#define ASCLIN_OVERSAMPLING              16U
#define PORT_IOCR_PC_WIDTH               5U
#define PORT_IOCR_PC_SHIFT(pin)          ((pin) * 8U + 3U)
#define PORT_IOCR_PC_MASK(shift)         (0x1FU << (shift))

static uint32_t reg_read(const struct uart_tc3xx_config *cfg, uint32_t off)
{
	return *(volatile uint32_t *)(cfg->base + off);
}

static void reg_write(const struct uart_tc3xx_config *cfg, uint32_t off, uint32_t val)
{
	*(volatile uint32_t *)(cfg->base + off) = val;
}

static void reg_write_cpu_endinit(const struct uart_tc3xx_config *cfg, uint32_t off, uint32_t val)
{
	uint32_t password = tricore_cpu_endinit_clear();

	reg_write(cfg, off, val);
	tricore_cpu_endinit_set(password);
}

static uint32_t mmio_read(uintptr_t addr)
{
	return *(volatile uint32_t *)addr;
}

static void mmio_write(uintptr_t addr, uint32_t val)
{
	*(volatile uint32_t *)addr = val;
}

static uint32_t iocr_pc(uint32_t mode, uint32_t shift)
{
	return ((mode >> 3) & ((1U << PORT_IOCR_PC_WIDTH) - 1U)) << shift;
}

static void uart_tc3xx_configure_pins(const struct uart_tc3xx_config *cfg)
{
	uint32_t tx_shift;
	uint32_t rx_shift;
	uint32_t iocr;

	if (cfg->pinmux_reg == 0U) {
		return;
	}

	tx_shift = PORT_IOCR_PC_SHIFT(cfg->tx_pin);
	rx_shift = PORT_IOCR_PC_SHIFT(cfg->rx_pin);
	iocr = mmio_read(cfg->pinmux_reg);
	iocr &= ~(PORT_IOCR_PC_MASK(tx_shift) | PORT_IOCR_PC_MASK(rx_shift));
	iocr |= iocr_pc(cfg->tx_mode, tx_shift) | iocr_pc(cfg->rx_mode, rx_shift);
	mmio_write(cfg->pinmux_reg, iocr);
}

static uint32_t uart_tc3xx_gcd(uint32_t a, uint32_t b)
{
	while (b != 0U) {
		uint32_t r = a % b;

		a = b;
		b = r;
	}

	return a;
}

static uint32_t uart_tc3xx_ceil_div(uint32_t a, uint32_t b)
{
	return (a + b - 1U) / b;
}

static uint32_t uart_tc3xx_calc_brg(uint32_t clock_frequency, uint32_t baudrate)
{
	uint32_t target = baudrate * ASCLIN_OVERSAMPLING;
	uint32_t gcd;
	uint32_t numerator;
	uint32_t denominator;
	uint32_t scale;
	uint32_t brg;

	if (clock_frequency == 0U || baudrate == 0U || (target / ASCLIN_OVERSAMPLING) != baudrate) {
		return (1U << ASCLIN_BRG_NUMERATOR_SHIFT) | 1U;
	}

	gcd = uart_tc3xx_gcd(target, clock_frequency);
	numerator = target / gcd;
	denominator = clock_frequency / gcd;

	scale = MAX(uart_tc3xx_ceil_div(numerator, 0xFFFU),
		    uart_tc3xx_ceil_div(denominator, 0xFFFU));

	if (scale > 1U) {
		numerator = (numerator + (scale / 2U)) / scale;
		denominator = (denominator + (scale / 2U)) / scale;
	}

	numerator = CLAMP(numerator, 1U, 0xFFFU);
	denominator = CLAMP(denominator, 1U, 0xFFFU);

	brg = (numerator << ASCLIN_BRG_NUMERATOR_SHIFT) |
	      (denominator << ASCLIN_BRG_DENOMINATOR_SHIFT);

	return brg;
}

static int uart_tc3xx_poll_in(const struct device *dev, unsigned char *c)
{
	const struct uart_tc3xx_config *cfg = dev->config;

	if ((reg_read(cfg, ASCLIN_RXFIFOCON) & ASCLIN_RXFIFOCON_FILL_MASK) == 0U) {
		return -1;
	}

	*c = (unsigned char)reg_read(cfg, ASCLIN_RXDATA);
	return 0;
}

static void uart_tc3xx_poll_out(const struct device *dev, unsigned char c)
{
	const struct uart_tc3xx_config *cfg = dev->config;
	uint32_t txfifocon;

	do {
		txfifocon = reg_read(cfg, ASCLIN_TXFIFOCON);
	} while ((txfifocon & ASCLIN_TXFIFOCON_FILL_MASK) != 0U);

	reg_write(cfg, ASCLIN_FLAGSCLEAR, UINT32_MAX);
	reg_write(cfg, ASCLIN_TXDATA, c);
}

int uart_tc3xx_device_init(struct device *dev)
{
	const struct uart_tc3xx_config *cfg = dev->config;
	uint32_t brg = uart_tc3xx_calc_brg(cfg->clock_frequency, cfg->baudrate);

	if (dev->state & EAS_DEVICE_STATE_READY)
		return 0;
	uart_tc3xx_configure_pins(cfg);
	reg_write_cpu_endinit(cfg, ASCLIN_CLC, reg_read(cfg, ASCLIN_CLC) & ~ASCLIN_CLC_DISR);
	while ((reg_read(cfg, ASCLIN_CLC) & ASCLIN_CLC_DISS) != 0U) {
	}
	reg_write(cfg, ASCLIN_CSR, ASCLIN_CSR_CLKSEL_NONE);
	reg_write(cfg, ASCLIN_FRAMECON, 0U);
	reg_write(cfg, ASCLIN_IOCR, ASCLIN_IOCR_ALTI_A);
	reg_write(cfg, ASCLIN_BRG, brg);
	reg_write(cfg, ASCLIN_BRD, 0U);
	reg_write(cfg, ASCLIN_BITCON,
		  (0U << ASCLIN_BITCON_PRESCALER_SHIFT) |
			  ((ASCLIN_OVERSAMPLING - 1U) << ASCLIN_BITCON_OVERSAMPLING_SHIFT) |
			  (8U << ASCLIN_BITCON_SAMPLEPOINT_SHIFT) | ASCLIN_BITCON_SM);
	reg_write(cfg, ASCLIN_DATCON, ASCLIN_DATCON_DATLEN_8);
	reg_write(cfg, ASCLIN_TXFIFOCON,
		  ASCLIN_TXFIFOCON_FLUSH | ASCLIN_TXFIFOCON_ENO | ASCLIN_TXFIFOCON_INW_1);
	reg_write(cfg, ASCLIN_RXFIFOCON,
		  ASCLIN_RXFIFOCON_FLUSH | ASCLIN_RXFIFOCON_ENI | ASCLIN_RXFIFOCON_OUTW_1);
	reg_write(cfg, ASCLIN_FLAGSCLEAR, UINT32_MAX);
	reg_write(cfg, ASCLIN_FRAMECON, ASCLIN_FRAMECON_STOP_1 | ASCLIN_FRAMECON_MODE_ASC);
	reg_write(cfg, ASCLIN_CSR, ASCLIN_CSR_CLKSEL_FAST);

	dev->state = EAS_DEVICE_STATE_READY;
	return 0;
}

const struct uart_driver_ops uart_tc3xx_driver_ops = {
	.poll_send = uart_tc3xx_poll_out,
	.poll_recv = uart_tc3xx_poll_in,
};
