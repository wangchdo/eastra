/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 MMU: one identity mapping, RAM cacheable, the rest Device
 *
 * Without the MMU every access at EL1 is to Device-nGnRnE memory: uncached,
 * and required to be naturally aligned.  That is fine for the first
 * instructions and tolerable under QEMU, which does not check alignment
 * -- and wrong for real hardware.  The C library assumes Normal memory
 * (newlib's memset() stores 16 bytes at a time to whatever alignment it
 * is given), so the first memset() of a structure that is not 16-byte
 * aligned faults.  The Raspberry Pi 4B did exactly that.
 *
 * arm64_mmu_init() turns the MMU and the caches on over a flat mapping
 * that needs no per-board description:
 *
 *   RAM, CONFIG_RAM_BASE .. +CONFIG_RAM_SIZE   Normal, write-back,
 *                                              cacheable, executable
 *                                              (rounded out to the 2 MB
 *                                              blocks that touch it)
 *   everything else, 0 .. 512 GB               Device-nGnRnE, execute never
 *
 * Virtual equals physical throughout, and addresses above 512 GB fault.
 * The tables cover 39 bits of virtual address with a level-1 table of
 * 1 GB slots: a slot without RAM is a single Device block descriptor, a
 * slot with RAM points at a level-2 table of 2 MB blocks.  Every thread
 * shares this one address space, so a context switch never touches
 * TTBR0_EL1.
 *
 * Device-nGnRnE, not Device-nGnRE: a posted write is not a done write.
 * On the BCM2711 two writes to the GIC-400 sent back to back lose the
 * second one, and arch_irq_connect() writes a line's priority and then
 * its enable -- the Raspberry Pi 4B lost its tick exactly so.  Zephyr,
 * NuttX and Linux give the controller nGnRnE there too.  Each access
 * now pays the trip to the device and back, which is next to nothing
 * compared with what the device does with it.
 *
 * A board selects ARM64_MMU and calls arm64_mmu_init() from
 * eas_board_init(), after whatever it has to do before RAM becomes
 * cacheable -- an exchange over the VideoCore firmware's mailbox on the
 * BCM2711, since the firmware is not part of the ARM's caches.  No
 * console exists that early, so what was mapped is reported by an
 * EARLY-level entry of this file (mmu_report()), once the console is
 * up.
 */

#include <stdint.h>

#include <eas/config.h>

#ifdef CONFIG_ARM64_MMU

#include <eas/init.h>
#include <eas/sys/printk.h>

#include "mmu.h"
#include "sysreg.h"

#define GB    (1ULL << 30)
#define BLOCK (1ULL << 21) /* 2 MB, the finest granularity here */

#define RAM_BASE ((uint64_t)CONFIG_RAM_BASE)
#define RAM_END  ((uint64_t)CONFIG_RAM_BASE + (uint64_t)CONFIG_RAM_SIZE)

/* Level-1 table: 39 bits of virtual address, 512 slots of 1 GB.  Every
 * slot that RAM reaches gets one level-2 table of its own. */
#define L1_SLOTS       512u
#define L2_SLOTS       512u
#define FIRST_RAM_SLOT (RAM_BASE / GB)
#define RAM_SLOTS      ((RAM_END - 1) / GB - FIRST_RAM_SLOT + 1u)

static uint64_t l1[L1_SLOTS] __attribute__((aligned(4096)));
static uint64_t l2[RAM_SLOTS][L2_SLOTS] __attribute__((aligned(4096)));

_Static_assert(CONFIG_RAM_SIZE > 0 && RAM_END <= (uint64_t)L1_SLOTS * GB,
	       "ARM64_MMU: RAM does not fit the 512 GB the tables cover");

/* Block and page descriptor fields (ARM DDI 0487, D8.8.3). */
#define DESC_VALID   (1ULL << 0)
#define DESC_TABLE   (1ULL << 1)
#define DESC_ATTR(n) ((uint64_t)(n) << 2)
#define DESC_SH_OSH  (2ULL << 8) /* Outer shareable: Device memory */
#define DESC_SH_ISH  (3ULL << 8) /* Inner shareable: Normal memory */
#define DESC_ACCESS  (1ULL << 10)
#define DESC_PXN     (1ULL << 53) /* never execute at EL1 */
#define DESC_UXN     (1ULL << 54) /* never execute at EL0 */

/* MAIR attribute indices.  AP is left at 0 in the descriptors: no
 * access at EL0, read/write at EL1. */
#define ATTR_DEVICE 0u /* Device-nGnRnE: see the head of the file */
#define ATTR_NORMAL 1u /* Normal, write-back, read/write-allocate */

#define MAIR_VALUE (((uint64_t)0x00 << (8u * ATTR_DEVICE)) | ((uint64_t)0xff << (8u * ATTR_NORMAL)))

/* TCR_EL1: 4 KB granule on both translation regimes, 39-bit virtual
 * addresses (hence the level-1 start), 40-bit physical addresses, and
 * page-table walks that are themselves cacheable. */
#define TCR_T0SZ(n)   ((uint64_t)(n) << 0)
#define TCR_IRGN0_WB  (1ULL << 8)
#define TCR_ORGN0_WB  (1ULL << 10)
#define TCR_SH0_ISH   (3ULL << 12)
#define TCR_T1SZ(n)   ((uint64_t)(n) << 16)
#define TCR_IRGN1_WB  (1ULL << 24)
#define TCR_ORGN1_WB  (1ULL << 26)
#define TCR_SH1_ISH   (3ULL << 28)
#define TCR_TG1_4K    (2ULL << 30)
#define TCR_IPS_40BIT (2ULL << 32)
#define TCR_VALUE                                                                                 \
	(TCR_T0SZ(25) | TCR_IRGN0_WB | TCR_ORGN0_WB | TCR_SH0_ISH | TCR_T1SZ(25) | TCR_IRGN1_WB | \
	 TCR_ORGN1_WB | TCR_SH1_ISH | TCR_TG1_4K | TCR_IPS_40BIT)

/* SCTLR_EL1 bits enable() touches. */
#define SCTLR_A (1ULL << 1)  /* A: set means Normal memory must be aligned */
#define SCTLR_M (1ULL << 0)  /* M: the MMU is on */
#define SCTLR_C (1ULL << 2)  /* C: data caches on */
#define SCTLR_I (1ULL << 12) /* I: instruction caches on */

/* A block descriptor for the page starting at @p pa: @p pa carries no
 * attribute bits of its own, so they are ORed in on top of it. */
static uint64_t block_desc(uint64_t pa, unsigned int attr, uint64_t share, int executable)
{
	uint64_t desc = pa | DESC_VALID | DESC_ATTR(attr) | share | DESC_ACCESS;

	if (!executable)
		desc |= DESC_PXN;
	return desc | DESC_UXN;
}

static void build_tables(void)
{
	const uint64_t first_slot = FIRST_RAM_SLOT;
	const uint64_t last_slot = FIRST_RAM_SLOT + RAM_SLOTS;
	unsigned int slot, i;

	for (slot = 0; slot < L1_SLOTS; slot++) {
		uint64_t slot_base = (uint64_t)slot * GB;
		uint64_t *table;

		if (slot < first_slot || slot >= last_slot) {
			/* No RAM in this gigabyte: one Device block. */
			l1[slot] = block_desc(slot_base, ATTR_DEVICE, DESC_SH_OSH, 0);
			continue;
		}

		table = l2[slot - FIRST_RAM_SLOT];
		for (i = 0; i < L2_SLOTS; i++) {
			uint64_t pa = slot_base + (uint64_t)i * BLOCK;

			table[i] = (pa + BLOCK > RAM_BASE && pa < RAM_END)
					   ? block_desc(pa, ATTR_NORMAL, DESC_SH_ISH, 1)
					   : block_desc(pa, ATTR_DEVICE, DESC_SH_OSH, 0);
		}
		l1[slot] = ((uint64_t)(uintptr_t)table & ~0xFFFULL) | DESC_VALID | DESC_TABLE;
	}
}

static void enable(void)
{
	uint64_t sctlr;

	ARM64_DSB_SY(); /* the tables are written before the walker reads them */
	SYSREG_WRITE(ttbr0_el1, (uint64_t)(uintptr_t)l1);
	SYSREG_WRITE(ttbr1_el1, (uint64_t)(uintptr_t)l1);
	SYSREG_WRITE(mair_el1, MAIR_VALUE);
	SYSREG_WRITE(tcr_el1, TCR_VALUE);
	/* The order from here on is the architecture's (ARM DDI 0487,
	 * D1.17.1): drop every stale EL0/EL1 translation, hold nothing
	 * in an I-cache that was filled without the MMU, and only then
	 * switch it all on. */
	ARM64_TLBI_VMALLE1();
	ARM64_DSB_NSH();
	ARM64_ISB();
	ARM64_IC_IALLU();
	ARM64_DSB_NSH();
	ARM64_ISB();

	/* SCTLR_EL1: clear A (Normal memory may be accessed unaligned),
	 * then M, C and I -- the MMU, the data caches, the instruction
	 * caches. */
	sctlr = SYSREG_READ(sctlr_el1);
	sctlr &= ~SCTLR_A;
	sctlr |= SCTLR_M | SCTLR_C | SCTLR_I;
	SYSREG_WRITE(sctlr_el1, sctlr);
	ARM64_ISB();
}

void arm64_mmu_init(void)
{
	build_tables();
	enable();
}

/** EARLY, prio 2: what arm64_mmu_init() mapped, read back from the
 *  register that decides (SCTLR_EL1: M for the MMU, C and I for the
 *  caches).  It runs in the same object as arm64_mmu_init(), which
 *  the board's call pulls into the image, so the entry is linked
 *  whenever the MMU code is. */
static int mmu_report(void)
{
	uint64_t sctlr = SYSREG_READ(sctlr_el1);

	printk("arm64: MMU %s, caches %s: RAM 0x%x-0x%x write-back, the rest device\n",
	       (sctlr & SCTLR_M) ? "on" : "OFF",
	       (sctlr & (SCTLR_C | SCTLR_I)) == (SCTLR_C | SCTLR_I) ? "on" : "OFF",
	       (unsigned)RAM_BASE, (unsigned)RAM_END);
	return 0;
}
EAS_SYS_INIT(mmu_report, EARLY, 2);

#endif /* CONFIG_ARM64_MMU */
