/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Raspberry Pi 4B board initialization
 *
 * Board hook called by eas_boot() (kernel/init.c) after BSS is
 * cleared and the boot stack is set up.  The VideoCore firmware
 * (start4.elf) loads kernel8.img at 0x80000 and enters it on CPU0
 * at EL2, non-secure, with the MMU and caches off; the kernel drops
 * to EL1 first (arch/arm64/head.S).  The peripherals are in
 * whatever state the firmware left them -- it does not route the
 * PL011 to the header pins -- so this hook muxes GPIO14/15 to the
 * PL011 itself, asks the firmware through its mailbox how much RAM
 * the ARM was granted, and turns the MMU on (arch/arm64/mmu.c):
 * until then every access is to uncached, alignment-checked Device
 * memory -- which is what keeps the mailbox exchange honest -- and
 * afterwards RAM is cacheable, as the C library assumes.  What the
 * hook cannot do is print: no console exists yet.  Everything else
 * is DT-driven and the same on every board: the generated EARLY
 * entries bring up the GIC and the PL011 (dt_init_early, prio 0),
 * then select the console and print the boot banner (prio 1); the
 * port reports the memory map it set up (prio 2), and this board's
 * report of what it found -- the exception level, the timer, the
 * GIC, the RAM grant -- follows as an EARLY entry of its own (prio
 * 3).  eas_boot() then initializes the kernel objects.  Interrupts
 * are left disabled here; the first eret into the initial thread
 * enables them.
 */

#include <eas/config.h>
#include "board.h"

#include <generated/dt_devices.h>
#include <eas/arch.h>
#include <eas/drivers/gic_v2.h>
#include <eas/drivers/gpio.h>
#include <eas/init.h>
#include <eas/sys/printk.h>
#include <mmu.h>
#include <sys_io.h>

#include "sysreg.h"

extern char __isr_stack_bottom__[];
extern char __isr_stack_top__[];

/* ---- VideoCore firmware mailbox ------------------------------------- */

/* The firmware answers "property tag" requests over the mailbox at
 * 0xfe00b880: ARM writes the address of a 16-byte-aligned tag buffer
 * to WRITE with the channel number in its low 4 bits, and polls
 * STATUS for the reply.  One tag is worth asking at bring-up:
 * GET_ARM_MEMORY.  The Pi 4B ships with 1, 2, 4 or 8 GB, but the
 * grant only ever covers the first GB minus the share the VideoCore
 * firmware keeps for itself (config.txt: gpu_mem) -- 1023 MB in that
 * GB on this board, 947 MB granted with gpu_mem=76 -- and the image is
 * linked for exactly one such grant (defconfig) -- a config.txt with
 * another gpu_mem would push the kernel heap past the grant, into
 * the firmware's memory, so the answer is checked against the link
 * here.  Every wait is bounded, so a mailbox that never answers
 * costs a message, not the boot. */
#define VC_MAILBOX_BASE       0xfe00b880u
#define VC_MBOX_READ          (VC_MAILBOX_BASE + 0x00u)
#define VC_MBOX_STATUS        (VC_MAILBOX_BASE + 0x18u)
#define VC_MBOX_WRITE         (VC_MAILBOX_BASE + 0x20u)
#define VC_MBOX_STATUS_FULL   (1u << 31)
#define VC_MBOX_STATUS_EMPTY  (1u << 30)
#define VC_MBOX_CHAN_PROPERTY 8u
#define VC_TAG_GET_ARM_MEMORY 0x00010005u
#define VC_MBOX_SPINS         2000000u

/* size, request code, tag (id, value size, value length), value
 * (base, size), end tag. */
static uint32_t vc_mbox_buf[8] __attribute__((aligned(16)));

/** Run the tag buffer through the property channel; 0 when the
 *  firmware answered the request. */
static int vc_mbox_prop(void)
{
	uint32_t msg = (uint32_t)(uintptr_t)vc_mbox_buf | VC_MBOX_CHAN_PROPERTY;
	uint32_t spins = 0;

	vc_mbox_buf[0] = sizeof(vc_mbox_buf);
	vc_mbox_buf[1] = 0;
	vc_mbox_buf[2] = VC_TAG_GET_ARM_MEMORY;
	vc_mbox_buf[3] = 8;
	vc_mbox_buf[4] = 0;
	vc_mbox_buf[5] = 0;
	vc_mbox_buf[6] = 0;
	vc_mbox_buf[7] = 0;
	ARM64_DSB_SY();

	while (sys_read32(VC_MBOX_STATUS) & VC_MBOX_STATUS_FULL) {
		if (++spins > VC_MBOX_SPINS)
			return -1;
	}
	sys_write32(VC_MBOX_WRITE, msg);

	spins = 0;
	for (;;) {
		while (sys_read32(VC_MBOX_STATUS) & VC_MBOX_STATUS_EMPTY) {
			if (++spins > VC_MBOX_SPINS)
				return -1;
		}
		if (sys_read32(VC_MBOX_READ) == msg)
			break;
	}
	ARM64_DSB_SY();

	return vc_mbox_buf[1] == 0x80000000u ? 0 : -1;
}

/** The firmware's answer, kept for board_report(): the base of the
 *  ARM's RAM and its size, and whether the mailbox answered at all. */
static int vc_grant_answered;
static uint32_t vc_grant_base;
static uint32_t vc_grant_size;

/** Ask the firmware how much RAM the ARM was granted.  Runs in
 *  eas_board_init(), where no console exists yet, so it only keeps
 *  the answer; board_report() has it checked against what the image
 *  was linked for once there is a console to say so on. */
static void board_firmware_query(void)
{
	vc_grant_answered = vc_mbox_prop() == 0;
	vc_grant_base = vc_mbox_buf[5];
	vc_grant_size = vc_mbox_buf[6];
}

/** Say what board_firmware_query() was told, and warn when the grant
 *  and the image's link size disagree. */
static void board_firmware_report(void)
{
	uint64_t granted, linked;

	if (!vc_grant_answered) {
		printk("[eastra] raspi4b: VideoCore mailbox gave no answer (RAM size "
		       "unverified)\n");
		return;
	}
	granted = (uint64_t)vc_grant_base + vc_grant_size;
	linked = (uint64_t)CONFIG_RAM_BASE + CONFIG_RAM_SIZE;
	printk("[eastra] raspi4b: firmware grants %u MB of ARM memory at 0x%x\n",
	       (unsigned)(vc_grant_size >> 20), (unsigned)vc_grant_base);

	if (granted < linked) {
		/* The kernel heap ends at the linked size: past the grant
		 * it would overwrite what the firmware kept for itself. */
		printk("[eastra] raspi4b: WARNING: the image is linked for %u MB, %u MB "
		       "more than the grant -- the heap would run into the firmware's "
		       "memory; match CONFIG_RAM_SIZE (defconfig) to gpu_mem (config.txt)\n",
		       (unsigned)(linked >> 20), (unsigned)((linked - granted) >> 20));
	} else if (granted > linked) {
		printk("[eastra] raspi4b: %u MB of the grant lies above the linked size, "
		       "unused\n",
		       (unsigned)((granted - linked) >> 20));
	}
}

/* The console UART rides the GPIO bank.  The firmware does not
 * route the PL011 to the header pins -- that is the operating
 * system's job -- so pin14/15 are muxed to it here (ALT0 =
 * UART0_TXD/RXD) through the standard GPIO API.  The RX pin gets a
 * pull-up so that an unconnected line idles high instead of reading
 * as a permanent break. */
static void board_uart_pins_init(void)
{
	gpio_config(DT_GPIO0, 14, GPIO_ALT0, GPIO_PULL_NONE);
	gpio_config(DT_GPIO0, 15, GPIO_ALT0, GPIO_PULL_UP);
}

void eas_board_init(void)
{
	board_uart_pins_init();

	/* Silent by necessity -- there is no console yet -- so the
	 * answer is kept for board_report(). */
	board_firmware_query();

	/* Last: RAM becomes cacheable from here on, and the VideoCore
	 * firmware is not part of the ARM's caches -- the mailbox
	 * exchange above had to happen before this. */
	arm64_mmu_init();
}

/** EARLY, prio 3: the DT entries (dt_init_early at prio 0 for the GIC
 *  and the PL011, dt_console_init at prio 1 for the console and the
 *  banner) and the port's own report (prio 2) have run. */
static int board_report(void)
{
	/* What the kernel is running on, one line each: the exception
	 * level tells whether the EL2 -> EL1 drop landed, and the
	 * generic timer's frequency is the number the tick is derived
	 * from (54 MHz on this SoC).  The GIC was brought up before the
	 * console existed, so its read-back is asked for here. */
	printk("[eastra] raspi4b: EL%u, generic timer %u Hz\n", (unsigned)ARM64_CURRENTEL_GET(),
	       (unsigned)SYSREG_READ(cntfrq_el0));
	gic_report();

	board_firmware_report();
	return 0;
}
EAS_SYS_INIT(board_report, EARLY, 3);
