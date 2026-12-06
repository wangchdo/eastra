/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 */

/**
 * @file
 * @brief ARM64 exception vector table, entries and context switch
 *
 * The exception vector table is the AArch64 layout: 16 slots of 128
 * bytes each (4 entry classes x 4 exception groups), 2K-aligned
 * (VBAR_EL1 points at g_trap_vector, installed by head.S during
 * boot).  Following the NuttX arm64 port (arm64_vector_table.S),
 * the register save sequence is inlined into every slot (it fits
 * well within the 128-byte budget) and only the branch to the class
 * handler (sync / irq / fiq / serror) sits at the slot end.  Keeping
 * the save in the slot means the handler is entered with the full
 * frame already on the interrupted stack and no registers still
 * live.
 *
 * The general registers go into the frame inside the slot; with
 * ARM64_FP_SUPPORT the FP/SIMD registers follow in
 * enter_exception_common -- a slot's 128 bytes cannot hold both --
 * still before any C code runs, so any code in the image may use
 * those registers (see arm64_context.h).
 *
 * Each class handler then switches to the dedicated ISR stack (saving
 * the interrupted sp across the C call, NuttX style: pass it in x0 and
 * receive the (possibly switched) frame back in x0) and calls its C
 * dispatcher.  The C dispatcher may request a context switch by
 * setting g_switch_target; the common exit performs it (save sp into
 * the current thread, load the target thread's sp) before restoring
 * the frame and eret.
 *
 * The restore path is careful about ordering: ELR/SPSR are staged
 * through scratch registers *before* the general registers are
 * reloaded, so the final ldp of x20/x21 etc. leaves the interrupted
 * thread's true register values in place (the previous implementation
 * clobbered x21/x22 with ELR/SPSR after restoring them -- corrupting
 * callee-saved state of the interrupted thread).
 */

#include "arm64_context.h"

    .extern arm64_trap_handler
    .extern arm64_irq_handler
    .extern arm64_fiq_handler
    .extern arm64_serror_handler
    .extern g_isr_nest_count
    .extern g_current_thread
    .extern g_switch_target
    .extern gic_v2_cpu_base
    .extern __isr_stack_top__

    .text

/* ---- Exception vector table (VBAR_EL1) ----------------------------------*/

    .align 11
    .global g_trap_vector
    .type g_trap_vector, @function

/**
 * Save the general registers below the interrupted sp, reserving the
 * whole frame.  Like the NuttX arm64_enter_exception macro this is
 * small enough to be inlined into each 128-byte vector slot.  Scratch
 * registers x0/x1 are consumed for ELR/SPSR (they are re-saved from
 * the frame).  With ARM64_FP_SUPPORT the frame also reserves room for
 * the FP/SIMD registers; enter_exception_common fills that in.  The
 * frame size is a multiple of 16 so the interrupted (ABI-aligned) sp
 * stays aligned while the C dispatcher runs.
 */
    .macro save_exception_frame xreg0, xreg1
	sub sp, sp, #ARM64_TF_SIZE
	stp x0, x1, [sp, #ARM64_TF_X0]
	stp x2, x3, [sp, #ARM64_TF_X2]
	stp x4, x5, [sp, #ARM64_TF_X4]
	stp x6, x7, [sp, #ARM64_TF_X6]
	stp x8, x9, [sp, #ARM64_TF_X8]
	stp x10, x11, [sp, #ARM64_TF_X10]
	stp x12, x13, [sp, #ARM64_TF_X12]
	stp x14, x15, [sp, #ARM64_TF_X14]
	stp x16, x17, [sp, #ARM64_TF_X16]
	stp x18, x19, [sp, #ARM64_TF_X18]
	stp x20, x21, [sp, #ARM64_TF_X20]
	stp x22, x23, [sp, #ARM64_TF_X22]
	stp x24, x25, [sp, #ARM64_TF_X24]
	stp x26, x27, [sp, #ARM64_TF_X26]
	stp x28, x29, [sp, #ARM64_TF_X28]
	str x30, [sp, #ARM64_TF_X30]
	mrs \xreg0, elr_el1
	mrs \xreg1, spsr_el1
	stp \xreg0, \xreg1, [sp, #ARM64_TF_ELR]
    .endm

/* One vector-table slot: the register save sequence inlined and a
 * branch to the class handler.  .align 7 (128) lands each slot on its
 * architectural boundary; the sequence fits the budget with room to
 * spare. */
    .macro vector_entry handler
    .align 7
	save_exception_frame x0, x1
	b	\handler
    .endm

g_trap_vector:
	/* Group 1: current EL, SP0 (cannot happen: SPSel == 1). */
	vector_entry arm64_vector_sync   /* Synchronous */
	vector_entry arm64_vector_irq    /* IRQ */
	vector_entry arm64_vector_fiq    /* FIQ  */
	vector_entry arm64_vector_serror /* SError */

	/* Group 2: current EL, SPx -- the running kernel / threads. */
	vector_entry arm64_vector_sync   /* Synchronous (incl. SVC) */
	vector_entry arm64_vector_irq    /* IRQ (timer, UART, ...)  */
	vector_entry arm64_vector_fiq    /* FIQ (GIC FIQ off, still) */
	vector_entry arm64_vector_serror /* SError */

	/* Group 3: lower EL, AArch64 (no EL0 in this port). */
	vector_entry arm64_vector_sync
	vector_entry arm64_vector_irq
	vector_entry arm64_vector_fiq
	vector_entry arm64_vector_serror

	/* Group 4: lower EL, AArch32 (no AArch32 in this port). */
	vector_entry arm64_vector_sync
	vector_entry arm64_vector_irq
	vector_entry arm64_vector_fiq
	vector_entry arm64_vector_serror
    .size g_trap_vector, .-g_trap_vector

/* ---- Exception entries ----------------------------------------------------*/

/**
 * Shared prologue for all exception classes: bump the ISR nesting
 * depth, switch to the dedicated ISR stack (staying put while still
 * booting on it -- g_current_thread == NULL -- or when already
 * nested) and call the C dispatcher with the frame pointer.  With
 * ARM64_FP_SUPPORT the FP/SIMD registers are saved into the frame
 * first.  The interrupted sp (frame base) is carried in x19 --
 * callee-saved, and already spilled to the frame -- so it survives
 * the C call.
 */
    .macro enter_exception_common handler
	ldr x20, =g_isr_nest_count
	ldr w21, [x20]
	add w21, w21, #1
	str w21, [x20]

	mov x19, sp

#ifdef CONFIG_ARM64_FP_SUPPORT
	/* The FP/SIMD registers of the interrupted context go into its
	 * frame, on the stack that was interrupted: sp still points
	 * there, so this has to come before the switch to the ISR stack.
	 * x0/x1 are free (the frame holds the real ones).  A nested
	 * exception takes the same path and thereby saves what the outer
	 * handler had in them. */
	stp	q0, q1, [sp, #ARM64_TF_FP]
	stp	q2, q3, [sp, #ARM64_TF_FP + 32]
	stp	q4, q5, [sp, #ARM64_TF_FP + 64]
	stp	q6, q7, [sp, #ARM64_TF_FP + 96]
	stp	q8, q9, [sp, #ARM64_TF_FP + 128]
	stp	q10, q11, [sp, #ARM64_TF_FP + 160]
	stp	q12, q13, [sp, #ARM64_TF_FP + 192]
	stp	q14, q15, [sp, #ARM64_TF_FP + 224]
	stp	q16, q17, [sp, #ARM64_TF_FP + 256]
	stp	q18, q19, [sp, #ARM64_TF_FP + 288]
	stp	q20, q21, [sp, #ARM64_TF_FP + 320]
	stp	q22, q23, [sp, #ARM64_TF_FP + 352]
	stp	q24, q25, [sp, #ARM64_TF_FP + 384]
	stp	q26, q27, [sp, #ARM64_TF_FP + 416]
	stp	q28, q29, [sp, #ARM64_TF_FP + 448]
	stp	q30, q31, [sp, #ARM64_TF_FP + 480]
	mrs	x0, fpsr
	mrs	x1, fpcr
	stp	x0, x1, [sp, #ARM64_TF_FPSR]
#endif

	cmp w21, #1
	b.hi 5f /* nested: already on the ISR stack */
	ldr x20, =g_current_thread
	ldr x20, [x20]
	cbz x20, 5f /* boot phase: no switch */
	ldr x0, =__isr_stack_top__
	mov sp, x0
5:
	mov x0, x19
	bl \handler
    .endm

arm64_vector_sync:
	enter_exception_common arm64_trap_handler
	b	arm64_exception_exit

arm64_vector_irq:
	enter_exception_common arm64_irq_handler
	b	arm64_exception_exit

arm64_vector_fiq:
	enter_exception_common arm64_fiq_handler
	b	arm64_exception_exit

arm64_vector_serror:
	enter_exception_common arm64_serror_handler
	b	arm64_exception_exit

/**
 * Common exit: back to the frame on the interrupted stack, drop the
 * nesting depth, perform a pending context switch (g_switch_target),
 * restore the register frame and eret into the (possibly switched)
 * thread.
 *
 * Ordering: ELR/SPSR are staged to the system registers *before* the
 * general registers are reloaded, so the final ldp of x21/x22 leaves
 * the interrupted thread's true values intact.
 */
arm64_exception_exit:
	mov sp, x19

	ldr x20, =g_isr_nest_count
	ldr w21, [x20]
	sub w21, w21, #1
	str w21, [x20]
	cbnz w21, 8f /* still nested: skip the context switch */

	/* x21 = &g_current_thread, x22 = switch target. */
	ldr x20, =g_switch_target
	ldr x22, [x20]
	cbz x22, 8f /* no switch requested */

	ldr x21, =g_current_thread
	ldr x1, [x21]
	cbz x1, 7f /* first switch: no current to save */

	str x19, [x1, #EAS_THREAD_SP_OFFSET] /* current->sp = frame sp */
7:
	str x22, [x21] /* g_current_thread = switch target */
	ldr x19, [x22, #EAS_THREAD_SP_OFFSET]
	mov sp, x19
	str xzr, [x20] /* g_switch_target = NULL */

	/* Entering a fresh context: release the kernel priority mask.
	 * PMR is CPU-global and not part of the saved frame, so the
	 * interrupted context's kernel critical section (a
	 * yield-inside-critical-section, e.g. eas_thread_sleep) would
	 * otherwise leak into the next thread -- whose first run is
	 * not behind a paired exit_critical, so the mask (and every
	 * key snapshot taken under it) is poisoned until a tick
	 * arrives, and the tick itself is gated by the poisoned mask:
	 * deadlock.  The ARMv7-M port clears PRIMASK/BASEPRI at this
	 * exact point for the same reason (its exit tail).  The
	 * resumed thread redoes its own nested state via
	 * eas_exit_critical(key) after its yield point. */
	/* The CPU interface of the controller in use: its base is a
	 * device-tree fact the GIC driver publishes, not a
	 * compile-time one. */
	ldr	x0, =gic_v2_cpu_base
	ldr	x0, [x0]
	add	x0, x0, #4 /* GICC_PMR */
	mov w1, #0xFF /* GIC_PMR_ALL: every priority passes */
	str w1, [x0]
	dsb sy
	isb 
8:
#ifdef CONFIG_ARM64_FP_SUPPORT
	/* The FP/SIMD state of the context being returned to: its frame
	 * is the one sp points at, switched or not.  No C code runs past
	 * this point, so nothing can clobber the registers again before
	 * eret; x21/x22 are scratch until they are reloaded below. */
	ldp	q0, q1, [sp, #ARM64_TF_FP]
	ldp	q2, q3, [sp, #ARM64_TF_FP + 32]
	ldp	q4, q5, [sp, #ARM64_TF_FP + 64]
	ldp	q6, q7, [sp, #ARM64_TF_FP + 96]
	ldp	q8, q9, [sp, #ARM64_TF_FP + 128]
	ldp	q10, q11, [sp, #ARM64_TF_FP + 160]
	ldp	q12, q13, [sp, #ARM64_TF_FP + 192]
	ldp	q14, q15, [sp, #ARM64_TF_FP + 224]
	ldp	q16, q17, [sp, #ARM64_TF_FP + 256]
	ldp	q18, q19, [sp, #ARM64_TF_FP + 288]
	ldp	q20, q21, [sp, #ARM64_TF_FP + 320]
	ldp	q22, q23, [sp, #ARM64_TF_FP + 352]
	ldp	q24, q25, [sp, #ARM64_TF_FP + 384]
	ldp	q26, q27, [sp, #ARM64_TF_FP + 416]
	ldp	q28, q29, [sp, #ARM64_TF_FP + 448]
	ldp	q30, q31, [sp, #ARM64_TF_FP + 480]
	ldp	x21, x22, [sp, #ARM64_TF_FPSR]
	msr	fpsr, x21
	msr	fpcr, x22
#endif
	/* Stage ELR/SPSR first: x21/x22 are scratch here. */
	ldp x21, x22, [sp, #ARM64_TF_ELR]
	msr elr_el1, x21
	msr spsr_el1, x22

	ldp x0, x1, [sp, #ARM64_TF_X0]
	ldp x2, x3, [sp, #ARM64_TF_X2]
	ldp x4, x5, [sp, #ARM64_TF_X4]
	ldp x6, x7, [sp, #ARM64_TF_X6]
	ldp x8, x9, [sp, #ARM64_TF_X8]
	ldp x10, x11, [sp, #ARM64_TF_X10]
	ldp x12, x13, [sp, #ARM64_TF_X12]
	ldp x14, x15, [sp, #ARM64_TF_X14]
	ldp x16, x17, [sp, #ARM64_TF_X16]
	ldp x18, x19, [sp, #ARM64_TF_X18]
	ldp x20, x21, [sp, #ARM64_TF_X20]
	ldp x22, x23, [sp, #ARM64_TF_X22]
	ldp x24, x25, [sp, #ARM64_TF_X24]
	ldp x26, x27, [sp, #ARM64_TF_X26]
	ldp x28, x29, [sp, #ARM64_TF_X28]
	ldr x30, [sp, #ARM64_TF_X30]
	add sp, sp, #ARM64_TF_SIZE
	eret

    .size arm64_exception_exit, .-arm64_exception_exit

    .section .note.GNU-stack,"",@progbits
