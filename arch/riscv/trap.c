/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief RISC-V trap dispatcher
 *
 * Entered from g_trap_vector with the full register set already
 * spilled.  Reads mcause to distinguish interrupts from exceptions.
 *
 * Syscalls (ecall with mcause = CAUSE_MACHINE_ECALL) are dispatched
 * by reading the syscall number from a7.  EAS_SYS_YIELD and
 * EAS_SYS_START perform scheduling and set g_switch_target so the
 * trap vector performs the actual register save/restore + sp switch
 * on exit.
 *
 * Interrupts are translated to kernel IRQ numbers (see <riscv_irq.h>)
 * and dispatched via eas_irq_dispatch().  After IRQ handling, if a
 * switch is pending (g_switch_target != NULL) the trap vector
 * performs it on exit -- deferred switching from ISR context.
 *
 * Other exceptions print a diagnostic and stop the system through
 * eas_panic().
 */

#include <eas/config.h>
#include "sys_io.h"
#include "riscv_csr.h"
#include "riscv_encoding.h"
#include "riscv_irq.h"
#include "riscv_context.h"
#include <eas/arch.h>
#include <eas/fatal.h>
#include <eas/irq.h>
#include <eas/syscall.h>
#include "sched.h"

static inline void puts_console(const char *s)
{
	while (*s) {
		if (*s == '\n')
			arch_putc('\r');
		arch_putc(*s++);
	}
}

static inline void putc_console(char c)
{
	if (c == '\n')
		arch_putc('\r');
	arch_putc(c);
}

/* Forward decl: the PLIC driver claims the pending external source and
 * dispatches it through eas_irq_dispatch() for each source id. */
extern void plic_dispatch(void);

/**
 * @brief Map a machine interrupt cause code to a kernel IRQ number.
 *
 * @return IRQ number, or -1 if the cause is not a recognized local
 *         interrupt (external interrupts are handled separately via
 *         the PLIC).
 */
static int mcause_to_irq(unsigned long code)
{
	switch (code) {
		case IRQ_M_SOFTWARE:
			return EAS_IRQ_RISCV_M_SOFTWARE;
		case IRQ_M_TIMER:
			return EAS_IRQ_RISCV_M_TIMER;
		case IRQ_M_EXTERNAL:
			return EAS_IRQ_RISCV_M_EXTERNAL;
		default:
			return -1;
	}
}

static const char *cause_name(unsigned long cause)
{
	switch (cause) {
		case CAUSE_MISALIGNED_FETCH:
			return "misaligned fetch";
		case CAUSE_FETCH_ACCESS:
			return "fetch access";
		case CAUSE_ILLEGAL_INSTRUCTION:
			return "illegal instruction";
		case CAUSE_BREAKPOINT:
			return "breakpoint";
		case CAUSE_MISALIGNED_LOAD:
			return "misaligned load";
		case CAUSE_LOAD_ACCESS:
			return "load access";
		case CAUSE_MISALIGNED_STORE:
			return "misaligned store";
		case CAUSE_STORE_ACCESS:
			return "store access";
		case CAUSE_USER_ECALL:
			return "user ecall";
		case CAUSE_SUPERVISOR_ECALL:
			return "supervisor ecall";
		case CAUSE_MACHINE_ECALL:
			return "machine ecall";
		default:
			return "unknown";
	}
}

static void print_hex(unsigned long val)
{
	puts_console("0x");
	for (int i = RISCV_XLEN - 4; i >= 0; i -= 4) {
		unsigned long d = (val >> i) & 0xF;
		putc_console((d < 10) ? ('0' + d) : ('a' + d - 10));
	}
}

/* ---- Syscall dispatch ---------------------------------------------------*/

/**
 * @brief Handle an ecall syscall.
 *
 * Reads the syscall number and first argument from the saved trap
 * frame (a7 and a0 slots).  Sets g_switch_target if a context switch
 * is needed.  Advances the saved mepc in the trap frame past the ecall
 * instruction so mret returns to the following instruction.
 *
 * @param frame  Pointer to the trap frame on the stack.
 */
static void handle_syscall(unsigned long *frame)
{
	unsigned long nr = frame[RISCV_TF_A7 / sizeof(unsigned long)];
	unsigned long arg0 = frame[RISCV_TF_A0 / sizeof(unsigned long)];
	struct eas_thread *next;

	/* Advance saved mepc past the ecall (4 bytes). */
	frame[RISCV_TF_MEPC / sizeof(unsigned long)] += 4;

	switch (nr) {
		case EAS_SYS_YIELD:
			ksched_resched();
			break;

		case EAS_SYS_START:
			/* a0 = first thread (passed by arch_syscall_start). */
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

void riscv_trap_handler(unsigned long *frame)
{
	unsigned long mcause = r_mcause();
	unsigned long code = mcause & MCAUSE_CODE_MASK;

	if (mcause & MCAUSE_IRQ_BIT) {
		/* Interrupt.  Local interrupts (timer/software) go straight to
		 * eas_irq_dispatch(); external interrupts are expanded by the
		 * PLIC driver into per-source dispatches. */
		if (code == IRQ_M_EXTERNAL) {
			plic_dispatch();
		} else {
			int irq = mcause_to_irq(code);
			if (irq >= 0)
				eas_irq_dispatch(irq);
			else {
				puts_console("unhandled interrupt: ");
				print_hex(code);
				putc_console('\n');
			}
		}
		return;
	}

	/* Exception. */
	if (code == CAUSE_MACHINE_ECALL) {
		handle_syscall(frame);
		return;
	}

	puts_console("exception: ");
	puts_console(cause_name(code));
	puts_console(" @ pc=");
	print_hex(r_mepc());
	puts_console(" mtval=");
	print_hex(r_mtval());
	putc_console('\n');

	/* The common stop (kernel/fatal.c): the board hook runs, and every
	 * interrupt is masked before the wait. */
	eas_panic("fatal exception (context above)");
}
