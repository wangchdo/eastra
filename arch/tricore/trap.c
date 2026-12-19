/* SPDX-License-Identifier: Apache-2.0 */
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <eas/arch.h>
#include <eas/thread.h>
#include <eas/syscall.h>
#include "sched.h"
#include "tricore.h"

extern char __tricore_csa_start[], __tricore_csa_end[];
static uint32_t boot_context;

static bool record_valid(uint32_t link)
{
	uintptr_t addr = (uintptr_t)tc_csa_addr(link);

	return (link & TC_PCXI_MASK) != 0 && addr >= (uintptr_t)__tricore_csa_start &&
	       addr <= (uintptr_t)__tricore_csa_end - 64;
}

bool tc_context_valid(uint32_t lower)
{
	if ((lower & TC_PCXI_UL) != 0 || !record_valid(lower))
		return false;
	uint32_t upper = tc_csa_addr(lower)[0];

	return (upper & TC_PCXI_UL) != 0 && record_valid(upper);
}

void tc_csa_release(uint32_t link)
{
	unsigned int key = arch_irq_lock();
	uint32_t cursor = link & TC_PCXI_MASK;
	uint32_t *tail = NULL;
	unsigned int count = 0;

	tc_dsync(); /* Flush any internally buffered CSA state before memory access. */
	/* Validate the complete chain before modifying the live free list.
	 * The bound catches cycles as well as corrupted addresses. */
	while (cursor != 0) {
		if (!record_valid(cursor) || ++count > CONFIG_TRICORE_CSA_COUNT)
			tc_fatal(3, 0xff);
		tail = tc_csa_addr(cursor);
		cursor = tail[0] & TC_PCXI_MASK;
	}
	if (tail != NULL) {
		tail[0] = tc_fcx() & TC_PCXI_MASK;
		tc_set_fcx(link & TC_PCXI_MASK);
	}
	arch_irq_restore(key);
}

static void thread_entry(void (*entry)(void *), void *arg)
{
	/* The boot chain is now detached from PCXI; only now may CALL reuse it. */
	if (boot_context != 0) {
		uint32_t saved = boot_context;

		boot_context = 0;
		tc_csa_release(saved);
	}
	entry(arg);
	eas_thread_exit(NULL);
	tc_fatal(0xff, 1);
}

void arch_stack_init(struct eas_thread *thread, void (*entry)(void *), void *arg)
{
	uintptr_t sp = ((uintptr_t)thread->stack_base + thread->stack_size) & ~(uintptr_t)7;
	unsigned int key = arch_irq_lock();

	tc_dsync();
	uint32_t lower_link = tc_fcx() & TC_PCXI_MASK;
	uint32_t upper_link;
	uint32_t next_link;

	thread->sp = NULL;
	if (sp < (uintptr_t)thread->stack_base + 64 || !record_valid(lower_link))
		goto out;
	upper_link = tc_csa_addr(lower_link)[0] & TC_PCXI_MASK;
	if (!record_valid(upper_link))
		goto out;
	next_link = tc_csa_addr(upper_link)[0] & TC_PCXI_MASK;
	/* Do not consume the depletion reserve, including by skipping over LCX. */
	uint32_t limit = tc_lcx() & TC_PCXI_MASK;
	if (lower_link == limit || upper_link == limit || !record_valid(next_link))
		goto out;

	tc_set_fcx(next_link);
	arch_irq_restore(key);
	uint32_t *lower = tc_csa_addr(lower_link);
	uint32_t *upper = tc_csa_addr(upper_link);

	memset(lower, 0, 64);
	memset(upper, 0, 64);
	upper[1] = 0x980u; /* supervisor, global registers writable, call-depth enabled */
	upper[2] = (uint32_t)sp;
	upper[3] = (uint32_t)thread_entry;
	lower[0] = upper_link | TC_PCXI_UL | TC_PCXI_PIE;
	lower[1] = (uint32_t)thread_entry;
	lower[8] = (uint32_t)entry; /* A4: first pointer argument */
	lower[9] = (uint32_t)arg;   /* A5: second pointer argument */
	thread->sp = (void *)lower_link;
	return;
out:
	arch_irq_restore(key);
}

void arch_thread_cleanup(struct eas_thread *thread)
{
	uint32_t saved = (uint32_t)thread->sp;

	thread->sp = NULL;
	if (saved != 0)
		tc_csa_release(saved);
}

uint32_t tc_context_switch(uint32_t saved)
{
	struct eas_thread *next = g_switch_target;

	if (!tc_context_valid(saved))
		tc_fatal(3, 0xfe);
	if (next == NULL)
		return saved;
	uint32_t target = (uint32_t)next->sp;

	if (!tc_context_valid(target))
		tc_fatal(3, 0xfd);
	if (g_current_thread != NULL)
		g_current_thread->sp = (void *)saved;
	else
		boot_context = saved;
	g_current_thread = next;
	g_switch_target = NULL;
	return target;
}

void arch_syscall_yield(void)
{
	register uint32_t nr __asm__("d8") = EAS_SYS_YIELD;

	__asm__ volatile("syscall 0" : "+d"(nr) : : "memory", "a11");
}

void arch_syscall_start(struct eas_thread *thread)
{
	register uint32_t nr __asm__("d8") = EAS_SYS_START;
	register uint32_t arg __asm__("d9") = (uint32_t)thread;

	__asm__ volatile("syscall 0" : "+d"(nr), "+d"(arg) : : "memory", "a11");
}

uint32_t tc_syscall_handler(uint32_t lower)
{
	if (!tc_context_valid(lower))
		tc_fatal(6, 0xff);
	uint32_t upper = tc_csa_addr(lower)[0];
	uint32_t *frame = tc_csa_addr(upper);

	switch (frame[4]) { /* saved D8 */
		case EAS_SYS_YIELD:
			ksched_resched();
			break;
		case EAS_SYS_START:
			if (g_current_thread != NULL)
				tc_fatal(6, EAS_SYS_START);
			g_switch_target = (struct eas_thread *)frame[5];
			break;
		default:
			tc_fatal(6, frame[4]);
	}
	/* SYSCALL stores the continuation PC; unlike RISC-V ECALL, no PC increment. */
	return tc_context_switch(lower);
}
