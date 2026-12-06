/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief STM32F4 RCC peripheral-clock gates, by register base
 *
 * The F4 memory map is fixed (RM0090 chapter 2), so a peripheral's
 * RCC enable bit is a pure function of its register base address.
 * Drivers open their own gate from their devicetree @c reg at init
 * time -- boards no longer hand-maintain one #define and one
 * sys_set_bits() line per peripheral.
 *
 * Covers the STM32F407 set (and its F42x neighbours where the
 * block exists on both).  Boards keep owning everything this table
 * cannot express: the clock *tree* (HSE/PLL/bus prescalers), the
 * SYSCFG selections that must precede a gate (e.g. the Ethernet
 * RMII pick, RM0090 8.5.5), and pin muxing.
 *
 * Not for STM32L4 or F1 parts -- their RCC layouts differ (e.g.
 * 0x40013800 is SYSCFG on the F4 but USART1 on the L4); a driver
 * built for those SoCs must not call this.
 */

#ifndef EAS_DRIVERS_STM32F4_RCC_H
#define EAS_DRIVERS_STM32F4_RCC_H

#include <stdint.h>

#include <sys_io.h>

/* RCC register offsets from the RCC base (RM0090 6.3). */
#define STM32F4_RCC_BASE    0x40023800u
#define STM32F4_RCC_AHB1ENR 0x30u
#define STM32F4_RCC_AHB3ENR 0x38u
#define STM32F4_RCC_APB1ENR 0x40u
#define STM32F4_RCC_APB2ENR 0x44u

/** One gate: register offset + enable bit for a peripheral base. */
struct stm32f4_rcc_gate {
	uint32_t base; /**< Peripheral register base (the DT reg).   */
	uint8_t reg;   /**< RCC enable-register offset.              */
	uint8_t bit;   /**< Enable bit in that register.             */
};

/** Gates for every peripheral this tree drives, base ascending. */
static const struct stm32f4_rcc_gate stm32f4_rcc_gates[] = {
	/* APB1: timers, low-speed serial. */
	{0x40000000u, STM32F4_RCC_APB1ENR, 0},  /* TIM2   */
	{0x40000400u, STM32F4_RCC_APB1ENR, 1},  /* TIM3   */
	{0x40000800u, STM32F4_RCC_APB1ENR, 2},  /* TIM4   */
	{0x40000C00u, STM32F4_RCC_APB1ENR, 3},  /* TIM5   */
	{0x40001000u, STM32F4_RCC_APB1ENR, 4},  /* TIM6   */
	{0x40001400u, STM32F4_RCC_APB1ENR, 5},  /* TIM7   */
	{0x40001800u, STM32F4_RCC_APB1ENR, 6},  /* TIM12  */
	{0x40001C00u, STM32F4_RCC_APB1ENR, 7},  /* TIM13  */
	{0x40002000u, STM32F4_RCC_APB1ENR, 8},  /* TIM14  */
	{0x40003800u, STM32F4_RCC_APB1ENR, 14}, /* SPI2 / I2S2 */
	{0x40003C00u, STM32F4_RCC_APB1ENR, 15}, /* SPI3 / I2S3 */
	{0x40004400u, STM32F4_RCC_APB1ENR, 17}, /* USART2 */
	{0x40004800u, STM32F4_RCC_APB1ENR, 18}, /* USART3 */
	{0x40004C00u, STM32F4_RCC_APB1ENR, 19}, /* UART4  */
	{0x40005000u, STM32F4_RCC_APB1ENR, 20}, /* UART5  */
	{0x40005400u, STM32F4_RCC_APB1ENR, 21}, /* I2C1   */
	{0x40005800u, STM32F4_RCC_APB1ENR, 22}, /* I2C2   */
	{0x40005C00u, STM32F4_RCC_APB1ENR, 23}, /* I2C3   */
	{0x40006400u, STM32F4_RCC_APB1ENR, 25}, /* CAN1   */
	{0x40006800u, STM32F4_RCC_APB1ENR, 26}, /* CAN2   */
	{0x40007000u, STM32F4_RCC_APB1ENR, 28}, /* PWR    */
	{0x40007400u, STM32F4_RCC_APB1ENR, 29}, /* DAC    */

	/* APB2: high-speed timers, serial, converters. */
	{0x40010000u, STM32F4_RCC_APB2ENR, 0},  /* TIM1   */
	{0x40010400u, STM32F4_RCC_APB2ENR, 1},  /* TIM8   */
	{0x40011000u, STM32F4_RCC_APB2ENR, 4},  /* USART1 */
	{0x40011400u, STM32F4_RCC_APB2ENR, 5},  /* USART6 */
	{0x40012000u, STM32F4_RCC_APB2ENR, 8},  /* ADC1   */
	{0x40012400u, STM32F4_RCC_APB2ENR, 9},  /* ADC2   */
	{0x40012800u, STM32F4_RCC_APB2ENR, 10}, /* ADC3   */
	{0x40012C00u, STM32F4_RCC_APB2ENR, 11}, /* SDIO   */
	{0x40013000u, STM32F4_RCC_APB2ENR, 12}, /* SPI1   */
	{0x40013800u, STM32F4_RCC_APB2ENR, 14}, /* SYSCFG */
	{0x40014000u, STM32F4_RCC_APB2ENR, 16}, /* TIM9   */
	{0x40014400u, STM32F4_RCC_APB2ENR, 17}, /* TIM10  */
	{0x40014800u, STM32F4_RCC_APB2ENR, 18}, /* TIM11  */

	/* AHB1: GPIO banks (bit = bank letter), DMA, Ethernet. */
	{0x40020000u, STM32F4_RCC_AHB1ENR, 0},  /* GPIOA */
	{0x40020400u, STM32F4_RCC_AHB1ENR, 1},  /* GPIOB */
	{0x40020800u, STM32F4_RCC_AHB1ENR, 2},  /* GPIOC */
	{0x40020C00u, STM32F4_RCC_AHB1ENR, 3},  /* GPIOD */
	{0x40021000u, STM32F4_RCC_AHB1ENR, 4},  /* GPIOE */
	{0x40021400u, STM32F4_RCC_AHB1ENR, 5},  /* GPIOF */
	{0x40021800u, STM32F4_RCC_AHB1ENR, 6},  /* GPIOG */
	{0x40021C00u, STM32F4_RCC_AHB1ENR, 7},  /* GPIOH */
	{0x40026000u, STM32F4_RCC_AHB1ENR, 21}, /* DMA1  */
	{0x40026400u, STM32F4_RCC_AHB1ENR, 22}, /* DMA2  */
	{0x40028000u, STM32F4_RCC_AHB1ENR, 25}, /* ETHMAC (+TX/RX, see below) */

	/* AHB3: external-memory controllers. */
	{0xA0000000u, STM32F4_RCC_AHB3ENR, 0}, /* FSMC  */
};

/**
 * @brief Open the RCC clock gate of the peripheral at @p base.
 *
 * Idempotent (read-modify-write set), safe any time after the clock
 * tree runs.  Ethernet note: the MAC clock gate needs the TX and RX
 * gates with it (bits 25..27); this opens all three so the ETH base
 * maps to a working DMA-capable MAC.
 *
 * @param base Peripheral register base address (e.g. the DT reg).
 * @return 0 on success, -1 when @p base is not in the table (a
 *         non-F4 peripheral, or a base typo -- fails loudly rather
 *         than leaving the peripheral dead).
 */
static inline int stm32f4_rcc_enable(uint32_t base)
{
	uint32_t bits = 0;

	for (unsigned int i = 0; i < sizeof(stm32f4_rcc_gates) / sizeof(stm32f4_rcc_gates[0]);
	     i++) {
		const struct stm32f4_rcc_gate *g = &stm32f4_rcc_gates[i];

		if (g->base != base)
			continue;
		/* The Ethernet MAC needs MAC+TX+RX gates together. */
		bits = (base == 0x40028000u) ? (7u << 25) : (1u << g->bit);
		sys_set_bits(STM32F4_RCC_BASE + g->reg, bits);
		return 0;
	}
	return -1;
}

#endif /* EAS_DRIVERS_STM32F4_RCC_H */
