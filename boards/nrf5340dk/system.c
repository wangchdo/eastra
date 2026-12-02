/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Nordic nRF5340 DK board initialization
 *
 * Board hook called by eas_boot() (kernel/init.c) after the reset
 * handler has copied .data and cleared .bss.  The clock bring-up
 * takes the application core from its 64 MHz reset source to the
 * full 128 MHz (SysTick counts HCLK, so it must run before the
 * kernel arms the tick); the UARTE generates its own baud clock
 * and muxes its PSEL pins inside its (early) device init -- so
 * beyond that this board only sequences the DT instances and the
 * console on top of them.
 */

#include <stdbool.h>
#include <stdint.h>

#include <eas/config.h>
#include "board.h"

#include <generated/dt_devices.h>
#include <eas/console.h>
#include <eas/drivers/uart.h>
#include <eas/sys/printk.h>
#include <sys_io.h>

/* ---- nRF5340 clock / regulator bring-up ------------------------- */

#define NRF_FICR_BASE  0x00FF0000u
#define NRF_CLOCK_BASE 0x50005000u

/** CLOCK.HFCLKCTRL: HCLK = HFCLK128M / 2^HCLK. */
#define NRF_CLOCK_HFCLKCTRL (NRF_CLOCK_BASE + 0x558u)
#define NRF_CLOCK_HCLK_DIV1 0u /* 128 MHz (1 = Div2: the 64 MHz reset state) */
#define NRF_SPU_BASE        0x50003000u

/** CLOCK.LFCLKSRC, nRF5340 encoding (NOT the nRF52's 0/1/2): 1 = LFRC,
 * 2 = LFXO, 3 = synthesized from HFCLK192M. */
#define NRF_CLOCK_LFCLKSRC      (NRF_CLOCK_BASE + 0x518u)
#define NRF_CLOCK_LFCLKSRC_LFXO 2u

/** CLOCK.HFCLKSRC / HFCLK192MSRC: 0 = internal oscillator, 1 =
 * XOSC32M (the 32 MHz crystal). */
#define NRF_CLOCK_HFCLKSRC         (NRF_CLOCK_BASE + 0x514u)
#define NRF_CLOCK_HFCLK192MSRC     (NRF_CLOCK_BASE + 0x580u)
#define NRF_CLOCK_HFCLKSRC_XOSC32M 1u

#define NRF_CLOCK_TASKS_HFCLKSTART    (NRF_CLOCK_BASE + 0x000u)
#define NRF_CLOCK_TASKS_LFCLKSTART    (NRF_CLOCK_BASE + 0x008u)
#define NRF_CLOCK_EVENTS_HFCLKSTARTED (NRF_CLOCK_BASE + 0x100u)
#define NRF_CLOCK_EVENTS_LFCLKSTARTED (NRF_CLOCK_BASE + 0x104u)

/** Polls allowed for EVENTS_LFCLKSTARTED: about 2 s at the 128 MHz
 * HCLK clock_init() has selected by then.  A crystal that already
 * oscillates re-arms within milliseconds; a cold one was measured on
 * the DK to need 0.1..1 s (see clocks_shared_init()). */
#define LFCLK_START_SPINS 20000000u

/** SPU.EXTDOMAIN[0].PERM: bit 4 = SECATTR (network-core bus accesses
 * carry the Secure attribute, so it may reach the shared RAM). */
#define NRF_SPU_EXTDOMAIN0_PERM    (NRF_SPU_BASE + 0x440u)
#define SPU_EXTDOMAIN_PERM_SECATTR (1u << 4)

/* ---- LFXO: the 32.768 kHz crystal on P0.00/P0.01 ------------------ */

/* GPIO0.PIN_CNF[n] (n = 0: XL1, 1: XL2): MCUSEL (bits 28..30) picks the
 * owner -- 0 = application MCU (the reset default), 3 = the peripheral
 * with dedicated pins.  OSCILLATORS.XOSC32KI.INTCAP: 0 = external load
 * capacitors, 1..3 = 6/7/9 pF internal; the nRF5340 DK is built for 7 pF
 * internal (its lfxo devicetree node). */
#define NRF_P0_BASE                          0x50842500u
#define NRF_GPIO_PIN_CNF                     0x200u
#define NRF_GPIO_PIN_CNF_MCUSEL_POS          28u
#define NRF_GPIO_PIN_CNF_MCUSEL_MASK         (7u << NRF_GPIO_PIN_CNF_MCUSEL_POS)
#define NRF_GPIO_PIN_CNF_MCUSEL_PERIPHERAL   (3u << NRF_GPIO_PIN_CNF_MCUSEL_POS)
#define NRF_OSCILLATORS_BASE                 0x50004000u
#define NRF_OSCILLATORS_XOSC32KI_INTCAP      (NRF_OSCILLATORS_BASE + 0x6D0u)
#define NRF_OSCILLATORS_XOSC32KI_INTCAP_C7PF 2u

/* ---- HFXO: the 32 MHz crystal on P0.27/P0.28 ------------------------ */
/** OSCILLATORS.XOSC32MCAPS (secure only): CAPVALUE in bits 4..0, ENABLE
 *  bit 8.  0 -- the reset value -- means "external load capacitors"; the
 *  DK carries none, so with it the crystal runs far enough off frequency
 *  that only tolerant receivers (a phone held against the board) decode
 *  the radio while e.g. a Raspberry Pi 4 sees nothing at all.  CAPVALUE
 *  per the nRF5340 PS (same arithmetic as Zephyr's soc/nordic/nrf53/soc.c):
 *      (((FICR.XOSC32MTRIM.SLOPE + 56) * (C_pF * 2 - 14))
 *       + ((FICR.XOSC32MTRIM.OFFSET - 8) << 4) + 32) >> 6
 *  with C_pF the crystal's load capacitance, 7.0..20.0 pF in 0.5 pF
 *  steps (XOSC32M_CAP_X2 holds it doubled). */
#define NRF_OSCILLATORS_XOSC32MCAPS        (NRF_OSCILLATORS_BASE + 0x5C4u)
#define NRF_OSCILLATORS_XOSC32MCAPS_ENABLE (1u << 8)
#define NRF_FICR_XOSC32MTRIM               (NRF_FICR_BASE + 0xC20u)
#define XOSC32MTRIM_SLOPE_MASK             0x1Fu
#define XOSC32MTRIM_OFFSET_POS             5
#define XOSC32MTRIM_OFFSET_MASK            0x1Fu
#define XOSC32M_CAP_X2                     16u /* 8 pF: the DK's crystal */

static void hfxo_caps_init(void)
{
	uint32_t trim = sys_read32(NRF_FICR_XOSC32MTRIM);
	uint32_t slope_field = trim & XOSC32MTRIM_SLOPE_MASK;
	uint32_t offset = (trim >> XOSC32MTRIM_OFFSET_POS) & XOSC32MTRIM_OFFSET_MASK;
	/* SLOPE is a 5-bit two's complement number: sign-extend it. */
	int32_t slope = (int32_t)(slope_field ^ 0x10u) - 0x10;
	uint32_t capvalue =
		(((slope + 56) * (XOSC32M_CAP_X2 - 14)) + ((int32_t)(offset - 8) << 4) + 32) >> 6;

	sys_write32(NRF_OSCILLATORS_XOSC32MCAPS,
		    NRF_OSCILLATORS_XOSC32MCAPS_ENABLE | (capvalue & 0x1Fu));
}

/* ---- CTRL-AP: APPROTECT soft branch ------------------------- */

/* UICR (0x00FF8000): APPROTECT @0x00, SECUREAPPROTECT @0x1C; both hold
 * 0x50FA50FA when the protection is disabled by software.  CTRL-AP
 * (0x50006000): APPROTECT { LOCK @0x540, DISABLE @0x544 },
 * SECUREAPPROTECT { LOCK @0x548, DISABLE @0x54C }. */
#define NRF_UICR_BASE                      0x00FF8000u
#define NRF_UICR_APPROTECT                 (NRF_UICR_BASE + 0x000u)
#define NRF_UICR_SECUREAPPROTECT           (NRF_UICR_BASE + 0x01Cu)
#define NRF_CTRLAP_BASE                    0x50006000u
#define NRF_CTRLAP_APPROTECT_DISABLE       (NRF_CTRLAP_BASE + 0x544u)
#define NRF_CTRLAP_SECUREAPPROTECT_DISABLE (NRF_CTRLAP_BASE + 0x54Cu)

/**
 * Re-open the debug port after a hard reset.  The APPROTECT soft
 * branch in CTRL-AP comes up locked on every POR or RESET-pin reset
 * and the firmware is expected to load it from UICR (Nordic's MDK
 * SystemInit -> nrf53_handle_approtect()).  Without that a debugger
 * attaching after power-up finds a locked port and "recovers" it with
 * an erase-all, wiping the image: on this DK every J-Link connect
 * after a power cycle printed "Device will be unsecured now" and left
 * the flash blank.  The write is a no-op when UICR.APPROTECT is erased
 * (protection deliberately on).
 */
static void approtect_soft_load(void)
{
	sys_write32(NRF_CTRLAP_APPROTECT_DISABLE, sys_read32(NRF_UICR_APPROTECT));
	sys_write32(NRF_CTRLAP_SECUREAPPROTECT_DISABLE, sys_read32(NRF_UICR_SECUREAPPROTECT));
}

static bool eng_a_silicon(void)
{
	/* Engineering A samples (FICR.INFO series 0x07, revision
	 * 0x02) carry errata 42 and 64; production silicon does not
	 * (nrf53_erratas.h). */
	return sys_read32(NRF_FICR_BASE + 0x130u) == 0x07u &&
	       sys_read32(NRF_FICR_BASE + 0x134u) == 0x02u;
}

/**
 * Take HCLK from the 64 MHz reset source to the full 128 MHz.
 * Sequence mirrors Nordic's MDK SystemInit
 * (system_nrf5340_application.c); the UARTE baud generator is
 * clocked independently, so the console line rate is unaffected.
 *
 * Sleep behavior note: in WFI the SoC gates HCLK, and SysTick --
 * which counts that very clock -- freezes with the core asleep.
 * With nothing else pending there is then no wake source at all:
 * the tick never fires, sleepers never wake, and the system only
 * stirs when a debugger or a UART byte kicks it (observed on the DK
 * as a test_kernel stall one line after the last console output;
 * triggering POWER TASKS_CONSTLAT did not keep HCLK up in WFI on
 * this board).  This SoC therefore selects ARM_IDLE_NO_WFI and the
 * idle thread spins until the tick moves to the always-on
 * LFCLK-domain RTC, like Nordic's own stacks do.
 */
/** Busy-wait until @p reg reads non-zero. */
static void wait_reg_set(uintptr_t reg)
{
	while (sys_read32(reg) == 0u)
		;
}

/**
 * wait_reg_set() with a deadline: gives up after @p spins polls and
 * returns false.  For an event that legitimately never arrives.
 */
static bool wait_reg_set_bounded(uintptr_t reg, uint32_t spins)
{
	while (sys_read32(reg) == 0u) {
		if (spins-- == 0u)
			return false;
	}
	return true;
}

/**
 * Hand the LF crystal pins to the LFXO and select its load capacitors.
 *
 * Out of reset P0.00/P0.01 belong to the application core as GPIO, so
 * the LFXO has no crystal until the (secure) application core routes
 * them -- what Zephyr's app-core soc_early_init_hook() does, and
 * nothing in eastra did.  With the pins unrouted the oscillator never
 * starts: EVENTS_LFCLKSTARTED never comes, the wait in
 * clocks_shared_init() parks the boot after a power cycle, and the
 * network core -- which requests the same LFXO -- parks in its own
 * pre-kernel clock init (z_main_thread all zeros, no console output,
 * RPMsg never touched).  The routing survives a soft reset, which is
 * how the board ever worked: a Zephyr image flashed just before left
 * the pins routed for the J-Link reset that followed.
 */
static void lfxo_init(void)
{
	for (uintptr_t pin = 0; pin < 2u; pin++) {
		uintptr_t cnf = NRF_P0_BASE + NRF_GPIO_PIN_CNF + 4u * pin;

		sys_write32(cnf, (sys_read32(cnf) & ~NRF_GPIO_PIN_CNF_MCUSEL_MASK) |
					 NRF_GPIO_PIN_CNF_MCUSEL_PERIPHERAL);
	}
	sys_write32(NRF_OSCILLATORS_XOSC32KI_INTCAP, NRF_OSCILLATORS_XOSC32KI_INTCAP_C7PF);
}

/**
 * Bring up the clocks the whole SoC shares.
 *
 * The LF and HF clock sources belong to the application core.  The
 * network core's firmware (Zephyr's hci_ipc, SoftDevice and open-source
 * LL builds alike) requests the same LFCLK source -- the LFXO,
 * LFCLKSRC = 2 -- and the 32 MHz crystal for its radio, and needs them
 * running before it boots: its clock driver waits for the LFCLK to come
 * up and, with the crystal dead, parks in its pre-kernel clock init
 * forever (observed: z_main_thread never initialized).  Zephyr's
 * application core does the equivalent at boot before releasing the
 * network core.
 */
static void clocks_shared_init(void)
{
	/* LFCLK: the 32.768 kHz crystal (lfxo_init() just wired it up).
	 * The wait is bounded: a crystal that already oscillates re-arms
	 * the event within milliseconds, a cold one needs 0.1..1 s, and
	 * past the budget boot goes on regardless -- the console must
	 * come up even with a broken crystal.  The network core is
	 * released much later, with the clock up either way. */
	lfxo_init();
	sys_write32(NRF_CLOCK_LFCLKSRC, NRF_CLOCK_LFCLKSRC_LFXO);
	sys_write32(NRF_CLOCK_TASKS_LFCLKSTART, 1);
	(void)wait_reg_set_bounded(NRF_CLOCK_EVENTS_LFCLKSTARTED, LFCLK_START_SPINS);

	/* HFCLK64M/128M source: the 32 MHz crystal.  HCLK stays
	 * 128 MHz; only the reference moves off the internal
	 * oscillator. */
	/* The load capacitors must be set before the oscillator starts:
	 * the radio's carrier accuracy depends on them. */
	hfxo_caps_init();
	sys_write32(NRF_CLOCK_HFCLK192MSRC, NRF_CLOCK_HFCLKSRC_XOSC32M);
	sys_write32(NRF_CLOCK_HFCLKSRC, NRF_CLOCK_HFCLKSRC_XOSC32M);
	sys_write32(NRF_CLOCK_TASKS_HFCLKSTART, 1);
	wait_reg_set(NRF_CLOCK_EVENTS_HFCLKSTARTED);

	/* Mark the network core's bus accesses Secure so it can reach
	 * the shared RAM once released (Zephyr's nrf53_cpunet_init). */
	sys_write32(NRF_SPU_EXTDOMAIN0_PERM, SPU_EXTDOMAIN_PERM_SECATTR);
}

static void clock_init(void)
{
	if (eng_a_silicon()) {
		/* Errata 64: VREGMAIN has an invalid configuration
		 * when the CPU runs at 128 MHz. */
		sys_write32(0x5000470Cu, 0x29u);
		sys_write32(0x5000473Cu, 0x03u);

		/* Errata 42: the HFCLKCTRL reset value is invalid;
		 * its write needs the approval key first. */
		sys_write32(0x50039530u, 0xBEEF0044u);
	}
	sys_write32(NRF_CLOCK_HFCLKCTRL, NRF_CLOCK_HCLK_DIV1);

	clocks_shared_init();
}

void eas_board_init(void)
{
	/* First of all: let a debugger attach without erasing us. */
	approtect_soft_load();

	clock_init();

	/* Pull up just the console UART for the boot banner (polled
	 * output); the full DT early batch and the console subsystem
	 * arrive as EARLY-level EAS_SYS_INIT entries (prio 0/10). */
	DT_ALIAS_SERIAL0_INIT();
	uart_console_set(DT_CONSOLE);
	printk("\n[eastra] nrf5340dk boot (armv8-m, 128 MHz)\n");
}
