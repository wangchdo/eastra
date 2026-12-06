/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF5340 DK board configuration
 */

#ifndef EAS_BOARD_NRF5340DK_BOARD_H
#define EAS_BOARD_NRF5340DK_BOARD_H

#include <eas/config.h>
#include <generated/dt_devices.h>

/** Heap region: from the end of the kernel image to the top of RAM
 *  (linker script symbols). */
extern char __heap_start__[];
extern char __heap_end__[];

/*
 * User LEDs 1-2 (green, active low, on the P0 bank).  Driven
 * through the generic GPIO API; the pins need no clock gate on
 * this SoC.
 */
#define BOARD_LED_GPIO_DEV DT_GPIO0
#define BOARD_LED_0_PIN    28u /* LED1 */
#define BOARD_LED_1_PIN    29u /* LED2 */

#endif /* EAS_BOARD_NRF5340DK_BOARD_H */
