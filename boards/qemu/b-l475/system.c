/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief QEMU b-l475e-iot01a board initialization
 *
 * Board hook called by eas_boot() (kernel/init.c) after the reset
 * handler has copied .data and cleared .bss.  Brings the console
 * path out of reset: peripheral clocks in RCC, pin muxing on GPIOA,
 * then the DT-generated USART instances and the console stream.
 *
 * The kernel keeps the chip in its reset clock state (MSI 4 MHz
 * feeds HCLK/PCLK, which QEMU's RCC model mirrors), so no PLL
 * bring-up is needed for UART or the SysTick tick.
 */

#include <eas/config.h>
#include "board.h"

#include <generated/dt_devices.h>
#include <eas/console.h>
#include <eas/drivers/uart.h>
#include <eas/arch.h>
#include <eas/sys/printk.h>
#include <sys_io.h>

/* ---- STM32L4 RCC / GPIOA (reset tree; see RM0394) ---------------- */

#define RCC_BASE     0x40021000u
#define RCC_AHB2ENR  (RCC_BASE + 0x4Cu) /* GPIO clocks                     */
#define RCC_APB1ENR1 (RCC_BASE + 0x58u) /* USART2 (bit 17)                */
#define RCC_APB2ENR  (RCC_BASE + 0x60u) /* USART1 (bit 14)                */

#define RCC_AHB2ENR_GPIOA   (1u << 0)
#define RCC_APB1ENR1_USART2 (1u << 17)
#define RCC_APB2ENR_USART1  (1u << 14)

#define GPIOA_BASE 0x48000000u
#define GPIO_MODER (GPIOA_BASE + 0x00u)
#define GPIO_AFRL  (GPIOA_BASE + 0x20u)
#define GPIO_AFRH  (GPIOA_BASE + 0x24u)

/* Alternate function 7 = USART1/2 on STM32L4. */
#define GPIO_AF7 7u

/* Program one pin's mode (00 input, 10 alternate) and AF number. */
static void gpio_pin_cfg(uint32_t moder_reg, unsigned pin, uint32_t mode, uint32_t afrl_reg,
			 unsigned af)
{
	uint32_t val = sys_read32(moder_reg);

	val &= ~(0x3u << (pin * 2u));
	val |= mode << (pin * 2u);
	sys_write32(moder_reg, val);

	uint32_t afr = sys_read32(pin < 8u ? afrl_reg : afrl_reg + 4u);
	uint32_t shift = (pin % 8u) * 4u;

	afr &= ~(0xFu << shift);
	afr |= af << shift;
	sys_write32(pin < 8u ? afrl_reg : afrl_reg + 4u, afr);
}

static void board_console_pins_init(void)
{
	/* Peripheral clocks: GPIOA plus both USART instances the DT
	 * declares (QEMU's RCC gates the models behind these bits). */
	sys_set_bits(RCC_AHB2ENR, RCC_AHB2ENR_GPIOA);
	sys_set_bits(RCC_APB2ENR, RCC_APB2ENR_USART1);
	sys_set_bits(RCC_APB1ENR1, RCC_APB1ENR1_USART2);

	/* USART1 on PA9/PA10, USART2 on PA2/PA3 (AF7).  QEMU wires
	 * the UART models to the chardev directly, so the mux only
	 * matters on real silicon -- harmless to set up both. */
	gpio_pin_cfg(GPIO_MODER, 9u, 2u, GPIO_AFRL, GPIO_AF7);
	gpio_pin_cfg(GPIO_MODER, 10u, 2u, GPIO_AFRL, GPIO_AF7);
	gpio_pin_cfg(GPIO_MODER, 2u, 2u, GPIO_AFRL, GPIO_AF7);
	gpio_pin_cfg(GPIO_MODER, 3u, 2u, GPIO_AFRL, GPIO_AF7);
}

void eas_board_init(void)
{
	board_console_pins_init();

	DT_USART1_INIT();
	DT_USART2_INIT();
	uart_console_set(DT_CONSOLE);
	printk("\n[eastra] qemu_b-l475 boot\n");
}
