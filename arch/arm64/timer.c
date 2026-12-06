/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 *   SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 generic timer tick source
 *
 * One of the two generic timers an EL1 kernel can drive provides the
 * kernel clock tick, chosen by ARM64_TIMER_VIRT (arch/arm64/Kconfig):
 *
 *   - the virtual timer: CNTVCT_EL0, CNTV_CVAL_EL0, CNTV_CTL_EL0,
 *     GIC PPI id 27
 *   - the non-secure physical timer (the default): CNTPCT_EL0,
 *     CNTP_CVAL_EL0, CNTP_CTL_EL0, GIC PPI id 30
 *
 * They count alike -- the boot code holds CNTVOFF_EL2 at 0 -- and
 * differ only in which line a firmware delivers to a non-secure
 * kernel.  CNTFRQ_EL0 gives the counter frequency, the comparator
 * the next deadline, the control register the enable bit.  The
 * kernel clock ISR calls arch_timer_rearm() to schedule the next
 * deadline.
 *
 * The timer's interrupt is the PPI named by ARM64_TIMER_PPI_ID
 * (arm64_irq.h); arch_timer_init() connects it to the interrupt
 * controller like any other device's line.
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/sys/printk.h>

#include "arm64_irq.h"
#include "sysreg.h"

#ifdef CONFIG_ARM64_TIMER_VIRT
#define ARCH_TIMER_CTR  cntvct_el0
#define ARCH_TIMER_CVAL cntv_cval_el0
#define ARCH_TIMER_CTL  cntv_ctl_el0
#else
#define ARCH_TIMER_CTR  cntpct_el0
#define ARCH_TIMER_CVAL cntp_cval_el0
#define ARCH_TIMER_CTL  cntp_ctl_el0
#endif

/* SYSREG_READ/WRITE stringify their argument, so a register picked
 * by macro goes in through one more expansion step. */
#define SYSREG_READ_REG(name)     SYSREG_READ(name)
#define SYSREG_WRITE_REG(name, v) SYSREG_WRITE(name, v)

#define ARCH_TIMER_NOW()           SYSREG_READ_REG(ARCH_TIMER_CTR)
#define ARCH_TIMER_SET_DEADLINE(t) SYSREG_WRITE_REG(ARCH_TIMER_CVAL, (t))
#define ARCH_TIMER_START()         SYSREG_WRITE_REG(ARCH_TIMER_CTL, 1u)

/* Reads of the counter over which it must have moved at least once. */
#define ARCH_TIMER_RUNNING_PROBES 100000u

static uint64_t timer_interval;

void arch_timer_init(void)
{
	uint64_t freq = SYSREG_READ(cntfrq_el0);
	uint64_t started = ARCH_TIMER_NOW();

	timer_interval = freq / CONFIG_TICKS_PER_SEC;
	if (timer_interval == 0)
		timer_interval = 1;

	/* The timer's line at the interrupt controller, the way every
	 * other device's line goes: into the kernel priority band (prio
	 * 1), so kernel critical sections -- GICC_PMR masking -- mask
	 * the tick with the rest of it.  The tick handler is in the
	 * kernel IRQ table by now: kclock_init() attached it before
	 * calling this. */
	arch_irq_connect(ARM64_TIMER_PPI_ID, 1);

	ARCH_TIMER_SET_DEADLINE(started + timer_interval);
	ARCH_TIMER_START(); /* ENABLE, not masked */

	/* The comparator only fires if the counter runs.  A firmware
	 * that leaves it halted (the counter has its own enable,
	 * CNTCR) would otherwise show as nothing but a kernel that
	 * prints and never ticks.  Bounded: a running counter moves on
	 * within a few reads. */
	for (unsigned int n = 0; n < ARCH_TIMER_RUNNING_PROBES && ARCH_TIMER_NOW() == started; n++)
		;
	if (ARCH_TIMER_NOW() == started)
		printk("arm64: generic timer counter is not running -- there will be no tick\n");
}

void arch_timer_rearm(void)
{
	uint64_t now = ARCH_TIMER_NOW();

	ARCH_TIMER_SET_DEADLINE(now + timer_interval);
}
