/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdint.h>
#include <stdbool.h>
#include "tc3xx_soc.h"

#define BIT(n) (1u << (n))

#define TC3XX_SCU_WDTCPU0_CON0  0xF003624Cu
#define TC3XX_SCU_WDTCPU0_CON1  0xF0036250u
#define TC3XX_SCU_WDTCPU_STRIDE 0x0Cu
#define TC3XX_SCU_WDTS_CON0     0xF00362A8u
#define TC3XX_SCU_WDTS_CON1     0xF00362ACu

#define TC3XX_SCU_OSCCON     0xF0036010u
#define TC3XX_SCU_SYSPLLSTAT 0xF0036014u
#define TC3XX_SCU_SYSPLLCON0 0xF0036018u
#define TC3XX_SCU_SYSPLLCON1 0xF003601Cu
#define TC3XX_SCU_PERPLLSTAT 0xF0036024u
#define TC3XX_SCU_PERPLLCON0 0xF0036028u
#define TC3XX_SCU_PERPLLCON1 0xF003602Cu
#define TC3XX_SCU_CCUCON0    0xF0036030u
#define TC3XX_SCU_CCUCON1    0xF0036034u
#define TC3XX_SCU_CCUCON2    0xF0036040u
#define TC3XX_SCU_CCUCON6    0xF0036080u

#define TC3XX_OSCCON_VALID_MASK   (BIT(1) | BIT(8))
#define TC3XX_OSCCON_CONFIG_MASK  0x001F0060u
#define TC3XX_OSCCON_CONFIG_VALUE 0x00050000u
#define TC3XX_PLLSTAT_PWDSTAT     BIT(1)
#define TC3XX_PLLSTAT_LOCK        BIT(2)
#define TC3XX_PLLSTAT_K2RDY       BIT(5)
#define TC3XX_PERPLLSTAT_K3RDY    BIT(4)
#define TC3XX_PLLCON0_PLLPWD      BIT(16)
#define TC3XX_PLLCON0_RESLD       BIT(18)
/* TC39xB stable fields; RESLD is a write-only lock-restart request. */
#define TC3XX_SYSPLLCON0_CONFIG_MASK 0xC701FE04u
#define TC3XX_PERPLLCON0_CONFIG_MASK 0x0701FE01u
#define TC3XX_SYSPLLCON1_CONFIG_MASK 0x00000007u
#define TC3XX_PERPLLCON1_CONFIG_MASK 0x00000707u
#define TC3XX_CCUCON_LCK             BIT(31)
#define TC3XX_CCUCON_UP              BIT(30)
#define TC3XX_CCUCON0_CLOCK_MASK     0x3FFF7FFFu
#define TC3XX_CCUCON0_CLKSEL_MASK    0x30000000u
#define TC3XX_CCUCON1_CLOCK_MASK     0x3F3F0FBFu
#define TC3XX_CCUCON1_CLKSEL_MASK    0x30300030u
#define TC3XX_CCUCON2_CLOCK_MASK     0x07003F0Fu
#define TC3XX_CCUCON2_CLKSEL_MASK    0x00003000u
#define TC3XX_CCUCON6_CPU0DIV_MASK   0x0000003Fu

/* 20 MHz crystal, 300 MHz system PLL and 100 MHz STM/SPB. */
#define TC3XX_SYSPLLCON0_300MHZ 0x40053A00u
#define TC3XX_SYSPLLCON1_300MHZ 0x00000001u
#define TC3XX_PERPLLCON0_320MHZ 0x00053E00u
#define TC3XX_PERPLLCON1_VALUE  0x00000101u
#define TC3XX_CCUCON0_DIVIDERS  0x07230133u
#define TC3XX_CCUCON0_RUN       0x17230133u
#define TC3XX_CCUCON1_VALUE     0x22000080u
#define TC3XX_CCUCON2_VALUE     0x00001202u
#define TC3XX_CLOCK_WAIT_LIMIT  10000000u

#define TC3XX_WDT_CON0_ENDINIT_SHIFT 0u
#define TC3XX_WDT_CON0_LCK_SHIFT     1u
#define TC3XX_WDT_CON0_PW_SHIFT      2u
#define TC3XX_WDT_CON0_REL_SHIFT     16u
#define TC3XX_WDT_CON1_DR_SHIFT      3u

#define TC3XX_WDT_CON0_PW_MASK  0x3FFFu
#define TC3XX_WDT_CON0_REL_MASK 0xFFFFu
#define TC3XX_WDT_PASSWORD_XOR  0x003Fu

static uint32_t tc3xx_core_index(void)
{
	uint32_t core_id;

	__asm__ volatile("mfcr %0, 0xFE1C" : "=d"(core_id));

	if (core_id > 5U) {
		core_id = 0U;
	}

	return core_id;
}

static volatile uint32_t *tc3xx_wdt_cpu_con0(void)
{
	return (volatile uint32_t *)(TC3XX_SCU_WDTCPU0_CON0 +
				     (tc3xx_core_index() * TC3XX_SCU_WDTCPU_STRIDE));
}

static volatile uint32_t *tc3xx_wdt_cpu_con1(void)
{
	return (volatile uint32_t *)(TC3XX_SCU_WDTCPU0_CON1 +
				     (tc3xx_core_index() * TC3XX_SCU_WDTCPU_STRIDE));
}

static uint32_t tc3xx_wdt_con0_rel(uint32_t con0)
{
	return (con0 >> TC3XX_WDT_CON0_REL_SHIFT) & TC3XX_WDT_CON0_REL_MASK;
}

static bool tc3xx_wdt_con0_locked(uint32_t con0)
{
	return ((con0 >> TC3XX_WDT_CON0_LCK_SHIFT) & 1U) != 0U;
}

static bool tc3xx_wdt_con0_endinit(uint32_t con0)
{
	return ((con0 >> TC3XX_WDT_CON0_ENDINIT_SHIFT) & 1U) != 0U;
}

static uint32_t tc3xx_wdt_con0_pack(uint32_t endinit, uint32_t lck, uint32_t password, uint32_t rel)
{
	return (endinit << TC3XX_WDT_CON0_ENDINIT_SHIFT) | (lck << TC3XX_WDT_CON0_LCK_SHIFT) |
	       ((password & TC3XX_WDT_CON0_PW_MASK) << TC3XX_WDT_CON0_PW_SHIFT) |
	       (rel << TC3XX_WDT_CON0_REL_SHIFT);
}

static void tc3xx_wdt_unlock_con0(volatile uint32_t *con0, uint32_t password)
{
	uint32_t value = *con0;
	uint32_t rel = tc3xx_wdt_con0_rel(value);

	if (tc3xx_wdt_con0_locked(value)) {
		*con0 = tc3xx_wdt_con0_pack(1U, 0U, password, rel);
	}
}

static uint32_t tc3xx_wdt_cpu_password(void)
{
	uint32_t pw = (*tc3xx_wdt_cpu_con0() >> TC3XX_WDT_CON0_PW_SHIFT) & TC3XX_WDT_CON0_PW_MASK;

	return pw ^ TC3XX_WDT_PASSWORD_XOR;
}

static uint32_t tc3xx_wdt_safety_password(void)
{
	volatile uint32_t *con0 = (volatile uint32_t *)TC3XX_SCU_WDTS_CON0;
	uint32_t pw = (*con0 >> TC3XX_WDT_CON0_PW_SHIFT) & TC3XX_WDT_CON0_PW_MASK;

	return pw ^ TC3XX_WDT_PASSWORD_XOR;
}

static void tc3xx_wdt_set_endinit(volatile uint32_t *con0, uint32_t password, bool enable)
{
	uint32_t rel;

	tc3xx_wdt_unlock_con0(con0, password);
	rel = tc3xx_wdt_con0_rel(*con0);
	*con0 = tc3xx_wdt_con0_pack(enable ? 1U : 0U, 1U, password, rel);

	while (tc3xx_wdt_con0_endinit(*con0) != enable) {
	}
}

static void tc3xx_wdt_disable(volatile uint32_t *con0, volatile uint32_t *con1, uint32_t password)
{
	uint32_t value;

	tc3xx_wdt_set_endinit(con0, password, false);
	value = *con1;
	value |= BIT(TC3XX_WDT_CON1_DR_SHIFT);
	*con1 = value;
	tc3xx_wdt_set_endinit(con0, password, true);
}

uint32_t tricore_cpu_endinit_clear(void)
{
	uint32_t password = tc3xx_wdt_cpu_password();

	tc3xx_wdt_set_endinit(tc3xx_wdt_cpu_con0(), password, false);

	return password;
}

void tricore_cpu_endinit_set(uint32_t password)
{
	tc3xx_wdt_set_endinit(tc3xx_wdt_cpu_con0(), password, true);
}

static uint32_t tc3xx_safety_endinit_clear(void)
{
	uint32_t password = tc3xx_wdt_safety_password();

	tc3xx_wdt_set_endinit((volatile uint32_t *)TC3XX_SCU_WDTS_CON0, password, false);

	return password;
}

static void tc3xx_safety_endinit_set(uint32_t password)
{
	tc3xx_wdt_set_endinit((volatile uint32_t *)TC3XX_SCU_WDTS_CON0, password, true);
}

static uint32_t tc3xx_reg_read(uintptr_t address)
{
	return *(volatile uint32_t *)address;
}

static void tc3xx_safety_reg_write(uintptr_t address, uint32_t value)
{
	uint32_t password = tc3xx_safety_endinit_clear();

	*(volatile uint32_t *)address = value;
	tc3xx_safety_endinit_set(password);
}

static bool tc3xx_wait_reg(uintptr_t address, uint32_t mask, uint32_t expected)
{
	for (uint32_t count = 0U; count < TC3XX_CLOCK_WAIT_LIMIT; count++) {
		if ((tc3xx_reg_read(address) & mask) == expected) {
			return true;
		}
		__asm__ volatile("nop");
	}

	return false;
}

static bool tc3xx_ccu_write(uintptr_t address, uint32_t value)
{
	if (!tc3xx_wait_reg(address, TC3XX_CCUCON_LCK, 0U)) {
		return false;
	}

	tc3xx_safety_reg_write(address, value);
	return tc3xx_wait_reg(address, TC3XX_CCUCON_LCK, 0U);
}

static void tc3xx_clock_delay(void)
{
	for (volatile uint32_t count = 0U; count < 100000U; count++) {
		__asm__ volatile("nop");
	}
}

static bool tc3xx_reg_matches(uintptr_t address, uint32_t mask, uint32_t value)
{
	return (tc3xx_reg_read(address) & mask) == (value & mask);
}

static bool tc3xx_clock_matches(void)
{
	return tc3xx_reg_matches(TC3XX_SCU_SYSPLLSTAT,
				 TC3XX_PLLSTAT_PWDSTAT | TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY,
				 TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY) &&
	       tc3xx_reg_matches(TC3XX_SCU_PERPLLSTAT,
				 TC3XX_PLLSTAT_PWDSTAT | TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY |
					 TC3XX_PERPLLSTAT_K3RDY,
				 TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY |
					 TC3XX_PERPLLSTAT_K3RDY) &&
	       tc3xx_reg_matches(TC3XX_SCU_OSCCON,
				 TC3XX_OSCCON_CONFIG_MASK | TC3XX_OSCCON_VALID_MASK,
				 TC3XX_OSCCON_CONFIG_VALUE | TC3XX_OSCCON_VALID_MASK) &&
	       tc3xx_reg_matches(TC3XX_SCU_SYSPLLCON0, TC3XX_SYSPLLCON0_CONFIG_MASK,
				 TC3XX_SYSPLLCON0_300MHZ) &&
	       tc3xx_reg_matches(TC3XX_SCU_SYSPLLCON1, TC3XX_SYSPLLCON1_CONFIG_MASK,
				 TC3XX_SYSPLLCON1_300MHZ) &&
	       tc3xx_reg_matches(TC3XX_SCU_PERPLLCON0, TC3XX_PERPLLCON0_CONFIG_MASK,
				 TC3XX_PERPLLCON0_320MHZ) &&
	       tc3xx_reg_matches(TC3XX_SCU_PERPLLCON1, TC3XX_PERPLLCON1_CONFIG_MASK,
				 TC3XX_PERPLLCON1_VALUE) &&
	       tc3xx_reg_matches(TC3XX_SCU_CCUCON0, TC3XX_CCUCON0_CLOCK_MASK | TC3XX_CCUCON_LCK,
				 TC3XX_CCUCON0_RUN) &&
	       tc3xx_reg_matches(TC3XX_SCU_CCUCON1, TC3XX_CCUCON1_CLOCK_MASK | TC3XX_CCUCON_LCK,
				 TC3XX_CCUCON1_VALUE) &&
	       tc3xx_reg_matches(TC3XX_SCU_CCUCON2, TC3XX_CCUCON2_CLOCK_MASK | TC3XX_CCUCON_LCK,
				 TC3XX_CCUCON2_VALUE) &&
	       tc3xx_reg_matches(TC3XX_SCU_CCUCON6, TC3XX_CCUCON6_CPU0DIV_MASK, 0U);
}

static bool tc3xx_clock_init(void)
{
	uint32_t osccon;
	uint32_t ccucon0;
	uint32_t pllcon0;

	/* A locked PLL alone does not establish its input or output frequency. */
	if (tc3xx_clock_matches()) {
		return true;
	}

	/* Commit the backup source before touching either live PLL. */
	ccucon0 = tc3xx_reg_read(TC3XX_SCU_CCUCON0);
	ccucon0 &= TC3XX_CCUCON0_CLOCK_MASK & ~TC3XX_CCUCON0_CLKSEL_MASK;
	if (!tc3xx_ccu_write(TC3XX_SCU_CCUCON0, ccucon0 | TC3XX_CCUCON_UP) ||
	    !tc3xx_wait_reg(TC3XX_SCU_CCUCON0, TC3XX_CCUCON0_CLKSEL_MASK, 0U)) {
		return false;
	}

	/* TC39xB requires PLL power-down before changing asynchronous N/P fields. */
	pllcon0 = tc3xx_reg_read(TC3XX_SCU_SYSPLLCON0);
	pllcon0 &= ~(TC3XX_PLLCON0_PLLPWD | TC3XX_PLLCON0_RESLD);
	tc3xx_safety_reg_write(TC3XX_SCU_SYSPLLCON0, pllcon0);
	pllcon0 = tc3xx_reg_read(TC3XX_SCU_PERPLLCON0);
	pllcon0 &= ~(TC3XX_PLLCON0_PLLPWD | TC3XX_PLLCON0_RESLD);
	tc3xx_safety_reg_write(TC3XX_SCU_PERPLLCON0, pllcon0);
	if (!tc3xx_wait_reg(TC3XX_SCU_SYSPLLSTAT, TC3XX_PLLSTAT_PWDSTAT, TC3XX_PLLSTAT_PWDSTAT) ||
	    !tc3xx_wait_reg(TC3XX_SCU_PERPLLSTAT, TC3XX_PLLSTAT_PWDSTAT, TC3XX_PLLSTAT_PWDSTAT)) {
		return false;
	}

	osccon = tc3xx_reg_read(TC3XX_SCU_OSCCON);
	osccon &= ~TC3XX_OSCCON_CONFIG_MASK;
	osccon |= TC3XX_OSCCON_CONFIG_VALUE; /* OSCVAL = 20 MHz - 15. */
	tc3xx_safety_reg_write(TC3XX_SCU_OSCCON, osccon);
	tc3xx_safety_reg_write(TC3XX_SCU_SYSPLLCON0,
			       TC3XX_SYSPLLCON0_300MHZ &
				       ~(TC3XX_PLLCON0_PLLPWD | TC3XX_PLLCON0_RESLD));
	/* K3 must be /1 or /2 before changing PERPLLCON0.DIVBY on TC39xB. */
	tc3xx_safety_reg_write(
		TC3XX_SCU_PERPLLCON1,
		(tc3xx_reg_read(TC3XX_SCU_PERPLLCON1) & TC3XX_SYSPLLCON1_CONFIG_MASK) |
			(TC3XX_PERPLLCON1_VALUE & ~TC3XX_SYSPLLCON1_CONFIG_MASK));
	tc3xx_safety_reg_write(TC3XX_SCU_PERPLLCON0,
			       TC3XX_PERPLLCON0_320MHZ &
				       ~(TC3XX_PLLCON0_PLLPWD | TC3XX_PLLCON0_RESLD));
	tc3xx_safety_reg_write(TC3XX_SCU_SYSPLLCON0,
			       TC3XX_SYSPLLCON0_300MHZ & ~TC3XX_PLLCON0_RESLD);
	tc3xx_safety_reg_write(TC3XX_SCU_PERPLLCON0,
			       TC3XX_PERPLLCON0_320MHZ & ~TC3XX_PLLCON0_RESLD);
	if (!tc3xx_wait_reg(TC3XX_SCU_SYSPLLSTAT, TC3XX_PLLSTAT_PWDSTAT | TC3XX_PLLSTAT_K2RDY,
			    TC3XX_PLLSTAT_K2RDY) ||
	    !tc3xx_wait_reg(TC3XX_SCU_PERPLLSTAT,
			    TC3XX_PLLSTAT_PWDSTAT | TC3XX_PLLSTAT_K2RDY | TC3XX_PERPLLSTAT_K3RDY,
			    TC3XX_PLLSTAT_K2RDY | TC3XX_PERPLLSTAT_K3RDY)) {
		return false;
	}

	/* Start with a conservative K2 divider while the PLL acquires lock. */
	tc3xx_safety_reg_write(TC3XX_SCU_SYSPLLCON1, 4U);
	tc3xx_safety_reg_write(TC3XX_SCU_PERPLLCON1, TC3XX_PERPLLCON1_VALUE);
	if (!tc3xx_wait_reg(TC3XX_SCU_SYSPLLSTAT, TC3XX_PLLSTAT_K2RDY, TC3XX_PLLSTAT_K2RDY) ||
	    !tc3xx_wait_reg(TC3XX_SCU_PERPLLSTAT, TC3XX_PLLSTAT_K2RDY | TC3XX_PERPLLSTAT_K3RDY,
			    TC3XX_PLLSTAT_K2RDY | TC3XX_PERPLLSTAT_K3RDY) ||
	    !tc3xx_wait_reg(TC3XX_SCU_OSCCON, TC3XX_OSCCON_VALID_MASK, TC3XX_OSCCON_VALID_MASK)) {
		return false;
	}

	tc3xx_safety_reg_write(TC3XX_SCU_SYSPLLCON0, TC3XX_SYSPLLCON0_300MHZ);
	tc3xx_safety_reg_write(TC3XX_SCU_PERPLLCON0, TC3XX_PERPLLCON0_320MHZ);
	tc3xx_clock_delay();

	if (!tc3xx_wait_reg(TC3XX_SCU_SYSPLLSTAT, TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY,
			    TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY) ||
	    !tc3xx_wait_reg(TC3XX_SCU_PERPLLSTAT,
			    TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY | TC3XX_PERPLLSTAT_K3RDY,
			    TC3XX_PLLSTAT_LOCK | TC3XX_PLLSTAT_K2RDY | TC3XX_PERPLLSTAT_K3RDY)) {
		return false;
	}

	/* Nonzero peripheral source selections must pass through zero. */
	if (!tc3xx_ccu_write(TC3XX_SCU_CCUCON1, TC3XX_CCUCON1_VALUE & ~TC3XX_CCUCON1_CLKSEL_MASK) ||
	    !tc3xx_ccu_write(TC3XX_SCU_CCUCON2, TC3XX_CCUCON2_VALUE & ~TC3XX_CCUCON2_CLKSEL_MASK) ||
	    !tc3xx_ccu_write(TC3XX_SCU_CCUCON0, TC3XX_CCUCON0_DIVIDERS) ||
	    !tc3xx_ccu_write(TC3XX_SCU_CCUCON1, TC3XX_CCUCON1_VALUE) ||
	    !tc3xx_ccu_write(TC3XX_SCU_CCUCON2, TC3XX_CCUCON2_VALUE)) {
		return false;
	}
	tc3xx_safety_reg_write(TC3XX_SCU_CCUCON6, 0U);
	if (!tc3xx_ccu_write(TC3XX_SCU_CCUCON0, TC3XX_CCUCON0_RUN | TC3XX_CCUCON_UP)) {
		return false;
	}

	/* Step K2 from /5 to /2 to avoid an abrupt supply-current jump. */
	for (uint32_t k2div = 3U; k2div >= 1U; k2div--) {
		tc3xx_safety_reg_write(TC3XX_SCU_SYSPLLCON1, k2div);
		if (!tc3xx_wait_reg(TC3XX_SCU_SYSPLLSTAT, TC3XX_PLLSTAT_K2RDY,
				    TC3XX_PLLSTAT_K2RDY)) {
			return false;
		}
		tc3xx_clock_delay();
	}

	return true;
}

void tc3xx_disable_watchdogs(void)
{
	tc3xx_wdt_disable(tc3xx_wdt_cpu_con0(), tc3xx_wdt_cpu_con1(), tc3xx_wdt_cpu_password());
	uint32_t password = tc3xx_safety_endinit_clear();
	volatile uint32_t *con1 = (volatile uint32_t *)TC3XX_SCU_WDTS_CON1;

	*con1 |= BIT(TC3XX_WDT_CON1_DR_SHIFT);
	tc3xx_safety_endinit_set(password);
}

void tc3xx_soc_init(void)
{
	if (!tc3xx_clock_init()) {
		for (;;)
			__asm__ volatile("debug");
	}
}
