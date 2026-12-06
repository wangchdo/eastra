/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

#include <stdbool.h>

#include <eas/arch.h>
#include <eas/irq.h>
#include <eas/thread.h>
#include <sched.h>

/*
 * Host-side ISR state, controllable by tests via eas_host_set_isr().
 * The real target port reads a hardware nesting counter; on the host
 * we just flip this bool.
 */
static bool g_host_in_isr;

void eas_host_set_isr(bool in_isr)
{
	g_host_in_isr = in_isr;
}

void arch_syscall_yield(void)
{
	ksched_resched();
	if (g_switch_target != NULL) {
		g_current_thread = g_switch_target;
		g_switch_target = NULL;
	}
}

void arch_syscall_start(struct eas_thread *thread)
{
	g_current_thread = thread;
}

void arch_stack_init(struct eas_thread *thread, void (*entry)(void *arg), void *arg)
{
	(void)entry;
	(void)arg;
	eas_thread_sp_set(thread, (char *)thread->stack_base + thread->stack_size);
}

/*
 * Simulated interrupt state: the host has no hardware mask, so
 * arch_irq_lock()/arch_irq_restore() track a nesting depth
 * instead.  The key is the pre-lock depth snapshot, so restore()
 * re-applies it exactly like the real ports' register keys --
 * including nesting.  arch_irq_enabled() reports the depth, so
 * tests can assert that a kernel API returned with every
 * critical section it entered properly exited (a past sem bug
 * returned from eas_sem_give() with the section still held --
 * unobservable without this).
 */
static unsigned int g_host_crit_depth;

unsigned int arch_irq_lock(void)
{
	return g_host_crit_depth++;
}

void arch_irq_restore(unsigned int key)
{
	g_host_crit_depth = key;
}

unsigned int arch_kernel_irq_lock(void)
{
	return arch_irq_lock();
}

void arch_kernel_irq_restore(unsigned int key)
{
	arch_irq_restore(key);
}

bool arch_irq_enabled(void)
{
	return g_host_crit_depth == 0;
}

bool arch_kernel_irq_enabled(void)
{
	return arch_irq_enabled();
}

void arch_cpu_idle(void)
{}

bool arch_in_isr(void)
{
	return g_host_in_isr;
}

void arch_timer_init(void)
{
	/* Host stub: no hardware timer to program. */
}

void arch_timer_rearm(void)
{
	/* Host stub: nothing to rearm. */
}

/* ---- Host IRQ arch hooks (see <eas/irq.h>) --------------------------*/

/* Host tests have no interrupt controller: map hw sources 1:1 onto
 * the kernel IRQ space so eas_irq_connect() is exercisable, and
 * pretend every controller operation succeeds. */

int arch_irq_hw_to_irq(unsigned int hw_irq)
{
	return (hw_irq < EAS_NR_IRQS) ? (int)hw_irq : -1;
}

int arch_irq_connect(unsigned int hw_irq, unsigned int prio)
{
	(void)hw_irq;
	(void)prio;
	return 0;
}

int arch_irq_disconnect(unsigned int hw_irq)
{
	(void)hw_irq;
	return 0;
}
