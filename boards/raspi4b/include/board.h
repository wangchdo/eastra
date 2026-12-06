/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Raspberry Pi 4B board configuration
 */

#ifndef EAS_BOARD_RASPI4B_BOARD_H
#define EAS_BOARD_RASPI4B_BOARD_H

#include <eas/config.h>

/** Heap region: from the end of the kernel image to the top of RAM
 *  (linker script symbols). */
extern char __heap_start__[];
extern char __heap_end__[];

#endif /* EAS_BOARD_RASPI4B_BOARD_H */
