/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 MMU control (internal interface)
 */

#ifndef ARM64_MMU_H
#define ARM64_MMU_H

/**
 * @brief Turn the MMU and the caches on over one identity mapping.
 *
 * RAM (CONFIG_RAM_BASE, CONFIG_RAM_SIZE) becomes Normal write-back
 * cacheable memory, everything else Device-nGnR, and virtual equals
 * physical (arch/arm64/mmu.c).  A board that selects ARM64_MMU calls
 * this from eas_board_init(), after whatever it must do while RAM is
 * still uncached -- using memory it shares with an agent outside the
 * ARM's caches, such as the VideoCore mailbox on the BCM2711.
 */
void arm64_mmu_init(void);

#endif /* ARM64_MMU_H */
