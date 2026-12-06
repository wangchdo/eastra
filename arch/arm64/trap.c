/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief ARM64 trap dispatchers (one per exception class)
 *
 * Each vector-table class entry lands in its own dispatcher after the
 * frame has been built and the stack switched (see head.S):
 *
 *   arm64_trap_handler()   synchronous: SVC syscalls dispatch to the
 *                          scheduler (g_switch_target); anything else
 *                          prints a diagnostic and stops the system
 *                          through eas_panic().
 *   arm64_irq_handler()    IRQ: the GIC is acknowledged, the id mapped
 *                          to a kernel IRQ and dispatched, then
 *                          end-of-interrupt is signalled.
 *   arm64_fiq_handler()    FIQ: never signalled (GIC FIQ forwarding
 *                          disabled); stops like a fault if it ever
 *                          fires.
 *   arm64_serror_handler()  SError: no external abort sources on this
 *                          port; stops with a diagnostic.
 *
 * All paths return through the common exception exit, which performs
 * a pending context switch before eret.
 */

#include <eas/config.h>
#include <eas/arch.h>
#include <eas/fatal.h>
#include <eas/irq.h>
#include <eas/syscall.h>
#include <eas/drivers/gic_v2.h>
#include "sysreg.h"
#include "arm64_context.h"
#include "arm64_irq.h"
#include "sched.h"

static void puts_console(const char *s)
{
	while (*s) {
		if (*s == '\n')
			arch_putc('\r');
		arch_putc(*s++);
	}
}

static void putc_console(char c)
{
	if (c == '\n')
		arch_putc('\r');
	arch_putc(c);
}

static void print_hex(unsigned long val)
{
	puts_console("0x");
	for (int i = 60; i >= 0; i -= 4) {
		unsigned long d = (val >> i) & 0xF;
		putc_console((d < 10) ? ('0' + d) : ('a' + d - 10));
	}
}

/** Dump the exception context, then stop the system through
 *  eas_panic() (never returns). */
static void print_fault_and_park(unsigned long *frame, unsigned int ec)
{
	puts_console("exception: EC=");
	print_hex(ec);
	puts_console(" @ pc=");
	print_hex(frame[ARM64_TF_ELR / 8]);
	puts_console(" lr=");
	print_hex(frame[ARM64_TF_X30 / 8]);
	puts_console(" far=");
	print_hex(SYSREG_READ(far_el1));
	putc_console('\n');
	for (int i = 0; i < 8; i++) {
		puts_console("  x");
		putc_console('0' + i);
		puts_console("=");
		print_hex(frame[i]);
		putc_console('\n');
	}

	/* The common stop (kernel/fatal.c): the board hook runs, and every
	 * interrupt is masked before the wait. */
	eas_panic("fatal exception (context above)");
}

/* ---- Syscall dispatch ----------------------------------------------------*/

/**
 * @brief Handle an SVC syscall.
 *
 * Reads the syscall number and argument from the saved frame (x7 and
 * x0).  YIELD reschedules; START sets g_switch_target so the exit
 * path enters the first thread.  The saved elr advances past the SVC
 * (4 bytes) so eret resumes after it.
 */
static void handle_syscall(unsigned long *frame)
{
	unsigned long nr = frame[ARM64_TF_X0 / 8 + 7]; /* x7 */
	unsigned long arg0 = frame[ARM64_TF_X0 / 8];   /* x0 */
	struct eas_thread *next;

	// frame[ARM64_TF_ELR / 8] += 4;

	switch (nr) {
		case EAS_SYS_YIELD:
			ksched_resched();
			break;

		case EAS_SYS_START:
			next = (struct eas_thread *)arg0;
			g_switch_target = next;
			break;

		default:
			puts_console("unknown syscall: ");
			print_hex(nr);
			putc_console('\n');
			break;
	}
}

void arm64_trap_handler(unsigned long *frame)
{
	unsigned long esr = SYSREG_READ(esr_el1);
	unsigned int ec = ARM64_ESR_EC(esr);

	if (ec == ARM64_EC_SVC_AARCH64) {
		handle_syscall(frame);
		return;
	}

	puts_console("unknown trap: ");
	print_hex(esr);
	putc_console('\n');
#ifndef CONFIG_ARM64_FP_SUPPORT
	/* FP/SIMD access stays trapped (head.S) in this configuration:
	 * the first instruction of a prebuilt library that uses those
	 * registers lands here. */
	if (ec == ARM64_EC_UNKNOWN) {
		puts_console("undefined instruction: FP/SIMD use is off "
			     "(CONFIG_ARM64_FP_SUPPORT); a prebuilt library -- newlib's "
			     "memset() and strlen() do -- needs it, or the built-in libc\n");
	}
#endif
	print_fault_and_park(frame, ec);
}

void arm64_irq_handler(unsigned long *frame)
{
	(void)frame;

	unsigned int id = gic_ack();
	if (id == GIC_SPURIOUS_ID) {
		gic_eoi(id);
		return;
	}

	int irq = arch_irq_hw_to_irq(id);
	if (irq >= 0)
		eas_irq_dispatch(irq);

	gic_eoi(id);
}

void arm64_fiq_handler(unsigned long *frame)
{
	/* FIQ cannot be signalled in this port (GIC FIQ forwarding is
	 * disabled); reaching here is a configuration error. */
	print_fault_and_park(frame, 0x100 /* FIQ */);
}

void arm64_serror_handler(unsigned long *frame)
{
	/* No external abort sources on this board; reaching here means
	 * real trouble (e.g. an async memory error).  ESR_EL1 holds the
	 * SError syndrome. */
	print_fault_and_park(frame, ARM64_ESR_EC(SYSREG_READ(esr_el1)));
}
