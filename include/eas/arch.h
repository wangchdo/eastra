/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Architecture porting interface
 *
 * Contract between the architecture-independent kernel and the
 * per-architecture port layer (under @c arch/<arch>/).  Each port
 * implements the functions declared here; the kernel provides weak
 * host stubs so the core can be compiled and tested on a host without
 * a real arch port.
 *
 * The interface is split into groups:
 *
 *   - @ref arch_syscall_yield  : trap into the scheduler (yield)
 *   - @ref arch_syscall_start  : trap into the scheduler (first thread)
 *   - @ref arch_stack_init     : build the initial stack frame
 *   - @ref arch_irq_*          : interrupt / critical-section control
 *
 * Context switching is performed inside the trap handler, not by a
 * direct arch call: a thread requests a switch with @c ecall, which
 * traps so the saved register state is consistent and all switches go
 * through one code path.
 *
 * Naming convention: arch-port symbols use the @c arch_ prefix, kept
 * short since the @c eas_ project prefix is already carried by the
 * header path (<eas/arch.h>) and the surrounding @c eas_thread_* /
 * @c eas_sched_* public APIs.
 */

#ifndef EAS_ARCH_H
#define EAS_ARCH_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>
#include <eas/config.h>

#ifdef __cplusplus
extern "C" {
#endif

struct eas_thread;

/* ---- Syscall-based context switching ------------------------------------*/

/**
 * @brief Request a scheduler yield via a syscall trap.
 *
 * Executes an @c ecall with a7 = EAS_SYS_YIELD.  The trap handler
 * re-queues the current thread, picks the next ready thread, saves
 * the current callee-saved registers onto the current stack, switches
 * to the next thread's saved stack, and returns into it.  When there
 * is no other ready thread the call is a no-op and returns immediately.
 *
 * The weak host default performs the same scheduling logic inline
 * (without a real trap) so host unit tests can exercise yield.
 */
void arch_syscall_yield(void);

/**
 * @brief Enter the first thread via a syscall trap.
 *
 * Executes an @c ecall with a7 = EAS_SYS_START, a0 = @p thread.  The
 * trap handler loads @p thread's initial stack and returns into its
 * entry trampoline.  This routine never returns to the caller.
 *
 * @param thread  First thread to run (never NULL).
 */
void arch_syscall_start(struct eas_thread *thread);

/* ---- Stack initialization -----------------------------------------------*/

/**
 * @brief Build the initial stack frame for a new thread.
 *
 * Sets up the stack so that when the scheduler first switches to
 * @p thread, the CPU "returns" into @p entry with argument @p arg.
 * The exact layout (PC, SP, callee-saved registers, PSW, etc.) is
 * arch-specific.
 *
 * @param thread     Thread being created (used to read stack_base/
 *                   stack_size and to write back the initial stack
 *                   pointer via @ref eas_thread_sp_set).
 * @param entry      Thread entry function.
 * @param arg        Argument passed to @p entry.
 *
 * The arch layer is expected to populate the thread's saved stack
 * pointer itself by calling @ref eas_thread_sp_set.  If arch-side
 * context allocation fails (e.g. hardware CSA exhaustion), leave the
 * saved stack pointer NULL so eas_thread_create() aborts cleanly.
 */
void arch_stack_init(struct eas_thread *thread, void (*entry)(void *arg), void *arg);

/* Called only after the thread is dormant, before its TCB/stack is reused
 * or freed. TriCore uses this to release the saved hardware CSA chain. */
#ifdef CONFIG_ARCH_THREAD_CLEANUP
void arch_thread_cleanup(struct eas_thread *thread);
#else
static inline void arch_thread_cleanup(struct eas_thread *thread)
{
	(void)thread;
}
#endif

/* ---- Interrupt / critical-section control -------------------------------*/

/**
 * @brief Disable all maskable interrupts on the current CPU.
 *
 * The hard mask: for sequences that must not be disturbed by any
 * interrupt at all.  Kernel critical sections do NOT need this --
 * they use @ref arch_kernel_irq_lock instead.
 *
 * @return An opaque "key" representing the previous interrupt state,
 *         to be passed to @ref arch_irq_restore.  May be a no-op
 *         on architectures without interrupt masking (e.g. host).
 */
unsigned int arch_irq_lock(void);

/**
 * @brief Restore the interrupt state saved by @ref arch_irq_lock.
 *
 * @param key  Value returned by the matching arch_irq_lock().
 */
void arch_irq_restore(unsigned int key);

/**
 * @brief Enter a kernel critical section on the current CPU.
 *
 * Masks the interrupts the kernel shares state with: everything
 * registered through eas_irq_connect(), the kernel timer tick and
 * the context-switch exception.  Unlike @ref arch_irq_lock this
 * does not necessarily mask every interrupt -- ports with
 * priority hardware leave a higher-priority tier live for
 * latency-critical ISRs (the ARMv7-M port masks via BASEPRI,
 * keeping priority-0 SVC and board-wired fast ISRs running).  Such
 * an ISR must not call any kernel API: it can preempt kernel
 * state updates mid-flight.  Ports without suitable hardware
 * implement this as arch_irq_lock().  Kernel code reaches this
 * pair through eas_enter_critical()/eas_exit_critical()
 * (<eas/kernel.h>).
 *
 * @return An opaque "key" for @ref arch_kernel_irq_restore.  May be
 *         a no-op on architectures without interrupt masking.
 */
unsigned int arch_kernel_irq_lock(void);

/**
 * @brief Leave a kernel critical section.
 *
 * @param key  Value returned by the matching arch_kernel_irq_lock().
 */
void arch_kernel_irq_restore(unsigned int key);

/**
 * @brief Query whether the kernel critical-section tier is
 *        currently released.
 *
 * Reports the state @ref arch_kernel_irq_lock manipulates
 * (BASEPRI on ARMv7-M, GICC_PMR on ARM64, mstatus.MIE on RISC-V,
 * the nesting simulation on the host) -- not the hard
 * arch_irq_lock() mask.  Lets tests assert that a kernel API
 * returns with every critical section it entered properly
 * exited.
 *
 * @return true if no kernel critical section is held.
 */
bool arch_kernel_irq_enabled(void);

/**
 * @brief Query whether interrupts are currently enabled.
 *
 * @return true if interrupts are enabled, false if masked.
 */
bool arch_irq_enabled(void);

/* ---- Interrupt controller hooks ------------------------------------------*/

/*
 * Hooks backing the kernel's eas_irq_connect()/eas_irq_disconnect()
 * (see <eas/irq.h>).  Each arch port implements them to translate a
 * hardware interrupt source id into the kernel IRQ number space and
 * to program the interrupt controller.  Not part of the driver-facing
 * API; drivers use eas_irq_connect()/eas_irq_disconnect() only.
 */

/**
 * @brief Translate a hardware interrupt source id to a kernel IRQ.
 *
 * @param hw_irq  Arch-defined hardware source (e.g. PLIC id).
 * @return Kernel IRQ number, or -1 if the id has no mapping.
 */
int arch_irq_hw_to_irq(unsigned int hw_irq);

/**
 * @brief Program the interrupt controller for a connected line.
 *
 * Sets the line priority and enables it.  Called by
 * eas_irq_connect() after the handler is registered.
 *
 * @param hw_irq  Arch-defined hardware source.
 * @param prio    Controller priority (0 = controller default).
 * @return 0 on success, non-zero on failure.
 */
int arch_irq_connect(unsigned int hw_irq, unsigned int prio);

/**
 * @brief Mask a hardware interrupt line at the controller.
 *
 * Called by eas_irq_disconnect() before the handler is detached.
 *
 * @param hw_irq  Arch-defined hardware source.
 * @return 0 on success, non-zero on failure.
 */
int arch_irq_disconnect(unsigned int hw_irq);

/* ---- Thread startup / idle ------------------------------------------------*/

/**
 * @brief Enter architecture low-power wait state.
 *
 * Called by the idle thread when there is no ready work.  A real port
 * typically executes @c wfi (RISC-V) or @c wfe (ARM) so the CPU halts
 * until the next interrupt.  The weak host default is a no-op.
 */
void arch_cpu_idle(void);

/**
 * @brief Query whether the current context is an interrupt context.
 *
 * Returns true when called from code running inside a trap/interrupt
 * handler (i.e. between the trap entry and the matching mret/iret).
 * The arch port maintains a nesting counter so nested interrupts are
 * accounted for; any non-zero depth means we are in ISR context.
 *
 * The weak host default returns false since host tests have no real
 * trap entry.
 *
 * @return true if executing in interrupt context, false otherwise.
 */
bool arch_in_isr(void);

void arch_putc(char c);

/* ---- Timer bring-up ------------------------------------------------------*/

/**
 * @brief Program the first timer deadline and enable the timer IRQ.
 *
 * Architecture bring-up for the hardware timer that drives the kernel
 * clock tick.  Programs the initial mtimecmp deadline and enables the
 * machine timer interrupt (mie.MTIE).  Called from kclock_init()
 * (inside eas_kernel_init()) right after the tick handler is
 * registered, so the first tick is never lost.
 *
 * The weak host default is a no-op so the kernel links and runs on a
 * host without real timer hardware.
 */
void arch_timer_init(void);

/**
 * @brief Rearm the hardware timer for the next tick.
 *
 * Called from the kernel clock ISR (clock_tick_handler in clock.c)
 * after the tick counter is advanced, to program the next deadline.
 * Implemented by the arch port (e.g. CLINT on RISC-V); the host stub
 * is a no-op so the kernel links and runs without real timer hardware.
 */
void arch_timer_rearm(void);

#ifdef __cplusplus
}
#endif

#endif /* EAS_ARCH_H */
