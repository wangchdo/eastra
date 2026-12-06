/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief GIC-400 interrupt controller driver
 *
 * Minimal GICv2 programming for a single CPU at EL1:
 *
 *   - GICD_CTLR / GICC_CTLR: quiesce, configure, then enable
 *   - GICD_IGROUPR: every line in group 1, where this kernel is
 *     allowed to say
 *   - GICD_ICENABLER / ICPENDR / ICACTIVER: forget whatever a boot
 *     firmware left behind
 *   - GICC_PMR: allow all priorities
 *   - GICD_ISENABLER<n>: enable the timer PPI and SPI lines
 *   - GICC_IAR / GICC_EOIR: acknowledge and complete
 *
 * The kernel clock tick arrives as PPI id ARM64_TIMER_PPI_ID (30 for
 * the physical timer, 27 for the virtual one: arch/arm64/Kconfig);
 * peripherals are SPIs (the PL011 is id 33 on QEMU virt, 153 on the
 * BCM2711).
 *
 * Two worlds share this file.  Under QEMU the GIC is seen in its
 * reset state -- everything disabled, pending and active registers
 * clear, a single security state -- and takes every write instantly.
 * On real hardware the kernel is handed a controller the boot
 * firmware has configured: interrupts can already be enabled,
 * pending or active, and the kernel runs non-secure, where it does
 * not own the interrupt groups.  The order below is written for that
 * world (and is harmless in QEMU's): disable both halves, wipe,
 * configure, enable -- and wait for the distributor wherever it
 * reports a pending write.  The group write is attempted and relied
 * on nowhere: on the BCM2711 it is ignored, the group register reads
 * zero, and the timer line is delivered all the same.
 *
 * gic_report() then prints what the controller says about itself --
 * its size, and the timer line's priority as read back -- once a
 * console exists to print it on.
 */

#include <eas/config.h>
#include "gic.h"
#include "sys_io.h"
#include "sysreg.h"
#include "arm64_irq.h"
#include <generated/autoconf.h>
#include <eas/sys/printk.h>

#define GICD_BASE CONFIG_GICD_BASE
#define GICC_BASE CONFIG_GICC_BASE

/* Distributor registers. */
#define GICD_CTLR       (GICD_BASE + 0x000)
#define GICD_TYPER      (GICD_BASE + 0x004)
#define GICD_ISENABLER  (GICD_BASE + 0x100)
#define GICD_ICENABLER  (GICD_BASE + 0x180)
#define GICD_ICPENDR    (GICD_BASE + 0x280)
#define GICD_ICACTIVER  (GICD_BASE + 0x380)
#define GICD_IPRIORITYR (GICD_BASE + 0x400)
#define GICD_IGROUPR    (GICD_BASE + 0x080)
#define GICD_ITARGETSR  (GICD_BASE + 0x800)

/* CPU interface registers. */
#define GICC_CTLR (GICC_BASE + 0x000)
#define GICC_PMR  (GICC_BASE + 0x004)
#define GICC_IAR  (GICC_BASE + 0x00C)
#define GICC_EOIR (GICC_BASE + 0x010)

/* GICD_CTLR: EnableGrp0 (bit 0) and EnableGrp1 (bit 1).  The kernel
 * puts every line in group 1; group 0 is enabled as well so the
 * sequence also works on a GIC with a single security state.  Register
 * Write Pending (bit 31) is set while the distributor applies a
 * write. */
#define GICD_ENABLE   3u
#define GICD_CTLR_RWP (1u << 31)
/* GICC_CTLR: the group enables (one per group at the distributor),
 * AckCtl, and no FIQEn (bit 3) so group 1 lines arrive as IRQ rather
 * than FIQ.  All three bits are needed, for two different controllers:
 *
 *   - BCM2711: a single security state.  The group registers read
 *     zero and bit 0 alone lets every line through; the other bits
 *     change nothing there.
 *   - QEMU virt: the group registers take the kernel's writes, so
 *     every line is group 1.  Without bit 1 the CPU interface is
 *     blind -- the distributor holds the lines as pending and HPPIR
 *     still reads 1022.  And QEMU's GIC has no security extensions,
 *     which makes it treat the CPU interface as Secure: a pending
 *     group 1 interrupt is then signalled, but an acknowledge without
 *     AckCtl returns 1022 instead of its id, so the line is never
 *     serviced and the kernel spins in the IRQ vector.
 */
#define GICC_ENABLE_GRP0 1u
#define GICC_ENABLE_GRP1 2u
#define GICC_ACK_CTL     4u
#define GICC_ENABLE      (GICC_ENABLE_GRP0 | GICC_ENABLE_GRP1 | GICC_ACK_CTL)
#define GIC_PMR_ALL   0xFFu
#define GIC_RWP_SPINS 1000000u

/** GICD_TYPER.ITLinesNumber: the number of 32-interrupt register sets. */
static unsigned int gic_lines(void)
{
	return (sys_read32(GICD_TYPER) & 0x1Fu) + 1u;
}

/**
 * Wait for the distributor to retire the last enable/disable/group
 * write.  QEMU never sets RWP; a real GIC-400 clears it within a few
 * cycles.  Bounded, so a dead distributor cannot hang the boot.
 */
static void gic_dist_wait_rwp(void)
{
	unsigned int spins = 0;

	while (sys_read32(GICD_CTLR) & GICD_CTLR_RWP) {
		if (++spins > GIC_RWP_SPINS)
			return;
	}
}

/** Write @p value to one distributor register per 32-interrupt set. */
static void gic_dist_broadcast(uintptr_t reg, uint32_t value)
{
	for (unsigned int set = 0; set < gic_lines(); set++)
		sys_write32(reg + set * 4u, value);
}

void gic_init(void)
{
	/* Quiesce both halves before touching anything a live controller
	 * could act on. */
	sys_write32(GICC_CTLR, 0);
	sys_write32(GICD_CTLR, 0);
	gic_dist_wait_rwp();

	/* Clean slate: nothing enabled, pending or active, and every
	 * line in group 1 where that is this kernel's to set.  Under
	 * QEMU the writes only restate the reset state. */
	gic_dist_broadcast(GICD_ICENABLER, ~0u);
	gic_dist_broadcast(GICD_ICPENDR, ~0u);
	gic_dist_broadcast(GICD_ICACTIVER, ~0u);
	gic_dist_broadcast(GICD_IGROUPR, ~0u);
	gic_dist_wait_rwp();

	/* Enable the timer PPI inside the kernel priority band, so
	 * kernel critical sections (GICC_PMR masking) mask the tick.
	 * gic_irq_enable() targets and enables the line. */
	gic_irq_set_priority(ARM64_TIMER_PPI_ID, 1);
	gic_irq_enable(ARM64_TIMER_PPI_ID);

	/* Distributor, then CPU interface: accept all priorities. */
	sys_write32(GICD_CTLR, GICD_ENABLE);
	gic_dist_wait_rwp();
	sys_write32(GICC_PMR, GIC_PMR_ALL);
	sys_write32(GICC_CTLR, GICC_ENABLE);
}

void gic_report(void)
{
	unsigned int id = ARM64_TIMER_PPI_ID;
	unsigned int prio = sys_read32(GICD_IPRIORITYR + (id / 4u) * 4u);

	prio = (prio >> ((id % 4u) * 8u)) & 0xFFu;
	printk("gic: %u interrupts, timer PPI %u priority 0x%02x\n", gic_lines() * 32u, id, prio);
}

void gic_irq_enable(unsigned int id)
{
	/* Route SPIs to CPU 0 (affinity 0b01).  PPIs (id 16..31) are
	 * per-CPU and ignore ITARGETSR, so skip them.  A real GIC-400
	 * resets the SPI target registers to 0 -- targeting here is what
	 * makes the line arrive at all; QEMU's model presets CPU 0. */
	if (id >= ARM64_GIC_SPI_BASE) {
		unsigned int reg = id / 4u;
		unsigned int shift = (id % 4u) * 8u;
		uint32_t val = sys_read32(GICD_ITARGETSR + reg * 4u);
		val = (val & ~(0xffu << shift)) | (0x01u << shift);
		sys_write32(GICD_ITARGETSR + reg * 4u, val);
		/* Clear any pending edge so the enable doesn't fire a
		 * stale interrupt. */
		sys_write32(GICD_ICPENDR + (id / 32u) * 4u, 1u << (id % 32u));
	}
	sys_write32(GICD_ISENABLER + (id / 32u) * 4u, 1u << (id % 32u));
	gic_dist_wait_rwp();
}

void gic_irq_disable(unsigned int id)
{
	sys_write32(GICD_ICENABLER + (id / 32u) * 4u, 1u << (id % 32u));
	gic_dist_wait_rwp();
}

void gic_irq_set_priority(unsigned int id, unsigned int prio)
{
	/* One byte per id, kernel prio in the MSBs (see gic.h). */
	unsigned int reg = id / 4u;
	unsigned int shift = (id % 4u) * 8u;
	uint32_t val = sys_read32(GICD_IPRIORITYR + reg * 4u);

	val = (val & ~(0xffu << shift)) | (uint32_t)((prio & 0xFu) << 4) << shift;
	sys_write32(GICD_IPRIORITYR + reg * 4u, val);
}

unsigned int gic_pmr_get(void)
{
	return sys_read32(GICC_PMR);
}

void gic_pmr_set(unsigned int pmr)
{
	sys_write32(GICC_PMR, pmr);
	/* The write crosses the bus to the GIC; serialize so the new
	 * mask governs from the next instruction (see gic.h). */
	ARM64_DSB_SY();
	ARM64_ISB();
}

unsigned int gic_ack(void)
{
	unsigned int id = sys_read32(GICC_IAR) & 0x3FFu;

	/* 1023 is "nothing to acknowledge"; 1022 means a pending line the
	 * CPU interface would not hand out (a group 1 interrupt to a read
	 * taken as Secure without AckCtl).  Neither names an interrupt:
	 * report both as spurious, so a caller cannot dispatch or complete
	 * a bogus id. */
	return (id >= 1022u) ? GIC_SPURIOUS_ID : id;
}

void gic_eoi(unsigned int id)
{
	sys_write32(GICC_EOIR, id & 0x3FFu);
}
