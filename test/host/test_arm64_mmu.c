/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 *
 * Host-side test for arch/arm64/mmu.c.
 *
 * The file under test is compiled into this translation unit so the
 * tables it builds can be inspected; its system-register writes land
 * in the recorders of include/sysreg.h and its barriers in a counter.
 * The memory layout is whatever the target was built with -- the
 * CMakeLists builds this once per layout, with CONFIG_RAM_BASE and
 * CONFIG_RAM_SIZE on the command line.
 */

#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "../../arch/arm64/mmu.c"

int eas_host_mmu_ops;

static const char *written_name[8];
static unsigned long long written_value[8];
static int written;

void eas_host_sysreg_write(const char *name, uint64_t value)
{
	assert(written < 8);
	written_name[written] = name;
	written_value[written] = value;
	written++;
}

unsigned long long eas_host_sysreg_read(const char *name)
{
	assert(strcmp(name, "sctlr_el1") == 0);
	return 0x30d00800ULL; /* the reset value, RES1 bits included */
}

void printk(const char *format, ...)
{
	(void)format;
}

/* What the descriptors must say, written from the ARM ARM (DDI 0487,
 * D8.8.3) rather than from mmu.c. */
#define DEV_BLOCK(pa) \
	(0x0060000000000601ULL | (pa)) /* valid, attr 0, outer-shareable, accessed, PXN+UXN */
#define RAM_BLOCK(pa) \
	(0x0040000000000705ULL | (pa)) /* valid, attr 1, inner-shareable, accessed, UXN */

static void expect_tables(void)
{
	unsigned int slot, i, tables = 0;

	assert(((uintptr_t)l1 & 0xfffU) == 0);
	assert(((uintptr_t)l2 & 0xfffU) == 0);

	for (slot = 0; slot < 512; slot++) {
		uint64_t base = (uint64_t)slot << 30;
		int has_ram = base < RAM_END && base + GB > RAM_BASE;

		if (!has_ram) {
			/* A gigabyte without RAM is one Device block. */
			assert(l1[slot] == DEV_BLOCK(base));
			continue;
		}

		/* A gigabyte with RAM points at its own level-2 table ... */
		assert(l1[slot] == ((((uint64_t)(uintptr_t)l2[tables]) & ~0xfffULL) | 3ULL));
		/* ... of 2 MB blocks: Normal where they touch RAM, Device
		 * everywhere else in that gigabyte. */
		for (i = 0; i < 512; i++) {
			uint64_t pa = base + ((uint64_t)i << 21);
			uint64_t want = (pa < RAM_END && pa + BLOCK > RAM_BASE) ? RAM_BLOCK(pa)
										: DEV_BLOCK(pa);

			assert(l2[tables][i] == want);
		}
		tables++;
	}
	assert(tables == (unsigned int)RAM_SLOTS);
}

static void expect_programmed(void)
{
	/* dsb sy, then: tlbi, dsb nsh, isb, ic iallu, dsb nsh, isb, isb */
	assert(eas_host_mmu_ops == 8);

	/* The level-1 table behind both translation regimes. */
	assert(written == 5);
	assert(strcmp(written_name[0], "ttbr0_el1") == 0);
	assert(written_value[0] == ((uint64_t)(uintptr_t)l1 & ~0xfffULL));
	assert(strcmp(written_name[1], "ttbr1_el1") == 0);
	assert(written_value[1] == written_value[0]);

	/* Attribute 0: Device-nGnRnE.  Attribute 1: Normal, write-back. */
	assert(strcmp(written_name[2], "mair_el1") == 0);
	assert(written_value[2] == 0xff00ULL);

	/* 4 KB granule for both regimes, 39-bit virtual addresses, 40-bit
	 * physical, cacheable table walks. */
	assert(strcmp(written_name[3], "tcr_el1") == 0);
	assert(written_value[3] == 0x2b5193519ULL);

	/* Everything the reset value had, less alignment checking, plus
	 * the MMU and both caches. */
	assert(strcmp(written_name[4], "sctlr_el1") == 0);
	assert(written_value[4] == ((0x30d00800ULL & ~2ULL) | 1ULL | 4ULL | 0x1000ULL));
}

int main(void)
{
	printf("  RAM 0x%llx-0x%llx: %u level-2 table(s)\n", (unsigned long long)RAM_BASE,
	       (unsigned long long)RAM_END, (unsigned int)RAM_SLOTS);

	build_tables();
	expect_tables();
	enable();
	expect_programmed();

	printf("test_arm64_mmu: OK\n");
	return 0;
}
