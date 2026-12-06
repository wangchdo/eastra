/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ALIENTEK Explorer STM32F407ZGT6 board configuration
 */

#ifndef EAS_BOARD_STM32F407ZG_EXPLORER_BOARD_H
#define EAS_BOARD_STM32F407ZG_EXPLORER_BOARD_H

#include <eas/config.h>
#include <generated/dt_devices.h>

/** Heap region: from the end of the kernel image to the top of RAM
 *  (linker script symbols). */
extern char __heap_start__[];
extern char __heap_end__[];

/*
 * User LEDs (active low, PF9/PF10 on the GPIOF bank).  Driven
 * through the generic GPIO API; the RCC clock gate lives in
 * system.c (clock_init()).
 */
#define BOARD_LED_GPIO_DEV DT_GPIOF
#define BOARD_LED_0_PIN    9u
#define BOARD_LED_1_PIN    10u

#endif /* EAS_BOARD_STM32F407ZG_EXPLORER_BOARD_H */
