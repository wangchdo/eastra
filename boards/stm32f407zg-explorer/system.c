/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ALIENTEK Explorer STM32F407ZGT6 board initialization
 *
 * Board hook called by eas_boot() (kernel/init.c) after the reset
 * handler has copied .data and cleared .bss.  Brings up the clock
 * tree, then the console path out of reset: peripheral clocks in
 * RCC, pin muxing on GPIOA, then the DT-generated USART instance
 * and the console stream.
 *
 * Clock tree (RM0090): the 8 MHz HSE crystal feeds the main PLL
 * (M = 8, N = 336, P = 2) for a 168 MHz HCLK; APB1 runs at 42 MHz
 * (HCLK/4) and APB2 at 84 MHz (HCLK/2), which is where USART1
 * hangs.  Flash runs 5 wait states (168 MHz at 3.3 V).  SysTick
 * counts against HCLK (CONFIG_ARM_SYSTICK_HZ).
 */

#include <eas/config.h>
#include "board.h"

#include <generated/dt_devices.h>
#include <eas/console.h>
#include <eas/drivers/gpio.h>
#include <eas/drivers/pinctrl.h>
#include <eas/drivers/uart.h>
#include <eas/arch.h>
#include <eas/sys/printk.h>
#include <sys_io.h>

/* ---- STM32F4 RCC / Flash (reset tree; see RM0090) ----------------- */

#define RCC_BASE    0x40023800u
#define RCC_CR      (RCC_BASE + 0x00u) /* clock control                  */
#define RCC_PLLCFGR (RCC_BASE + 0x04u) /* PLL configuration              */
#define RCC_CFGR    (RCC_BASE + 0x08u) /* clock configuration            */
#define RCC_AHB1ENR (RCC_BASE + 0x30u) /* GPIO clocks                    */
#define RCC_APB2ENR (RCC_BASE + 0x44u) /* USART1 (console path)          */

#define RCC_CR_HSEON  (1u << 16)
#define RCC_CR_HSERDY (1u << 17)
#define RCC_CR_PLLON  (1u << 24)
#define RCC_CR_PLLRDY (1u << 25)

#define RCC_AHB1ENR_GPIOA  (1u << 0)
#define RCC_AHB1ENR_GPIOB  (1u << 1)
#define RCC_AHB1ENR_GPIOC  (1u << 2)
#define RCC_AHB1ENR_GPIOD  (1u << 3)
#define RCC_AHB1ENR_GPIOE  (1u << 4)
#define RCC_AHB1ENR_GPIOF  (1u << 5)
#define RCC_AHB1ENR_GPIOG  (1u << 6)
#define RCC_AHB1ENR_PWR    (1u << 28)
#define RCC_APB2ENR_USART1 (1u << 4)

/* PWR clock control: VOS (RM0090 5.4.1) selects the main regulator
 * output.  Scale 1 (VOS=1, the F407 reset default) is required for
 * HCLK 168 MHz -- set it explicitly rather than trusting the
 * clone's reset value. */
#define PWR_BASE   0x40007000u
#define PWR_CR     (PWR_BASE + 0x00u)
#define PWR_CR_VOS (1u << 14)

/* CFGR bus prescalers: AHB /1, APB1 /4 (42 MHz), APB2 /2 (84 MHz). */
#define RCC_CFGR_HPRE_DIV1  (0u << 4)
#define RCC_CFGR_PPRE1_DIV4 (5u << 10)
#define RCC_CFGR_PPRE2_DIV2 (4u << 13)
#define RCC_CFGR_SW_PLL     2u
#define RCC_CFGR_SWS_PLL    (2u << 2)

/* Main PLL from the 8 MHz HSE crystal: VCO in 1 MHz, VCO 336 MHz,
 * SYSCLK 168 MHz; Q = 7 keeps the 48 MHz peripheral clock exact
 * (USB/SDIO, unused for now). */
#define RCC_PLLCFGR_HSE_PLL168                                     \
	(8u /* M */ | (336u << 6) /* N */ | (0u << 16) /* P: /2 */ \
	 | (1u << 22) /* source: HSE */ | (7u << 24) /* Q: 48 MHz */)

/* ---- Flash latency + caches (RM0090, ACR) -------------------------- */

#define FLASH_ACR             (0x40023C00u + 0x00u)
#define FLASH_ACR_LATENCY_5WS 5u
#define FLASH_ACR_PRFTEN      (1u << 8)  /* prefetch buffer            */
#define FLASH_ACR_ICEN        (1u << 9)  /* instruction cache          */
#define FLASH_ACR_DCEN        (1u << 10) /* data cache                */

/* ---- GPIO / USART pinout (RM0090) --------------------------------- */

static void clock_init(void)
{
	uint32_t cfgr;

	/* Regulator Scale 1 before the PLL rise (RM0090 5.4.1): the
	 * VOS=1 setting that 168 MHz requires.  The PWR block needs
	 * its AHB1 gate open first. */
	sys_set_bits(RCC_AHB1ENR, RCC_AHB1ENR_PWR);
	sys_set_bits(PWR_CR, PWR_CR_VOS);

	/* Start the external crystal and wait for it to stabilise.
	 * The 8 MHz crystal is soldered on the board, so an
	 * unconditional wait matches the ST reference bring-up. */
	sys_set_bits(RCC_CR, RCC_CR_HSEON);
	while ((sys_read32(RCC_CR) & RCC_CR_HSERDY) == 0)
		;

	/* Flash: 5 wait states for the 168 MHz rise, and the prefetch
	 * buffer + I/D caches on (RM0090 3.7.1) -- code runs from
	 * flash, so without the caches every fetch eats the wait
	 * states.  One write sets all four fields. */
	sys_write32(FLASH_ACR,
		    FLASH_ACR_LATENCY_5WS | FLASH_ACR_PRFTEN | FLASH_ACR_ICEN | FLASH_ACR_DCEN);

	/* Bus prescalers, then the main PLL. */
	cfgr = sys_read32(RCC_CFGR);
	cfgr &= ~((0xFu << 4) | (0x7u << 10) | (0x7u << 13));
	cfgr |= RCC_CFGR_HPRE_DIV1 | RCC_CFGR_PPRE1_DIV4 | RCC_CFGR_PPRE2_DIV2;
	sys_write32(RCC_CFGR, cfgr);
	sys_write32(RCC_PLLCFGR, RCC_PLLCFGR_HSE_PLL168);
	sys_set_bits(RCC_CR, RCC_CR_PLLON);
	while ((sys_read32(RCC_CR) & RCC_CR_PLLRDY) == 0)
		;

	/* Switch SYSCLK to the PLL and wait for the handover. */
	cfgr = sys_read32(RCC_CFGR);
	cfgr = (cfgr & ~0x3u) | RCC_CFGR_SW_PLL;
	sys_write32(RCC_CFGR, cfgr);
	while ((sys_read32(RCC_CFGR) & 0xCu) != RCC_CFGR_SWS_PLL)
		;

	/* Peripheral clock gates for everything the board uses:
	 * every later pin/peripheral write needs its gate open --
	 * writes to an unclocked block are silently dropped on the
	 * bus.  GPIOA carries the console pins, GPIOB the bit-bang
	 * I2C pins, GPIOC/GPIOG the Ethernet RMII pins, GPIOF the
	 * user LEDs, USART1 the console stream. */
	sys_set_bits(RCC_AHB1ENR, RCC_AHB1ENR_GPIOA | RCC_AHB1ENR_GPIOB | RCC_AHB1ENR_GPIOC |
					  RCC_AHB1ENR_GPIOD | RCC_AHB1ENR_GPIOE |
					  RCC_AHB1ENR_GPIOF | RCC_AHB1ENR_GPIOG);
	sys_set_bits(RCC_APB2ENR, RCC_APB2ENR_USART1);
}

/* ---- Bring-up ------------------------------------------------------- */

#ifdef CONFIG_ETH_STM32

/** PHY hard-reset assert (the only Ethernet bit that is board
 *  policy): the YT8512C (PD3, active
 * low, external 4.7K pull-up
 *  + 100 nF) comes out of the board power ramp wedged more often
 *
 * than not, so it is held cleanly in reset until main.c releases
 *  it from thread context --
 * eas_board_init() predates the kernel
 *  tick, where the only delay primitive would be an
 * uncalibrated
 *  busy-wait loop.  RMII selection, MAC clocks and pin muxing are
 *  the driver's.
 */
static void board_phy_reset_assert(void)
{
	gpio_config(DT_GPIOD, 3u, GPIO_DIR_OUTPUT, GPIO_PULL_NONE);
	gpio_set(DT_GPIOD, 3u, false);
}

#endif /* CONFIG_ETH_STM32 */

void eas_board_init(void)
{
	clock_init();

	/* Ethernet init is "late" (declared in the driver's DT
	 * template): dt_init_early() skips it, and the SYSTEM-level
	 * entry (main.c prio 40/50) runs it in thread context --
	 * the PHY reset release and the net_if registration must
	 * happen after the net stack.  The PHY stays held in reset
	 * until then. */
#ifdef CONFIG_ETH_STM32
	board_phy_reset_assert();
#endif

	/* Every DT pin group, one early pass (the AUTOSAR Port_Init
	 * shape): the pads are muxed before any device inits, so the
	 * pin-blind drivers arrive with their pins already set.  The
	 * exceptions re-apply their own groups -- eth owns the RMII
	 * ordering inside its init, the SD-slot hosts trade the pins
	 * per session. */
	pinctrl_apply_all();

	/* Pull up just the console UART for the boot banner (polled
	 * output); the full DT early batch and the console subsystem
	 * arrive as EARLY-level EAS_SYS_INIT entries (prio 0/10). */
	DT_USART1_INIT();
	uart_console_set(DT_CONSOLE);
	printk("\n[eastra] stm32f407zg-explorer boot\n");
}