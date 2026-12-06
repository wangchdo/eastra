/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 */

/**
 * @file
 * @brief ARM64 boot entry
 *
 * _start is entered at the board's load address (linked first via the
 * .text.boot section).  Two entry paths exist:
 *
 *   - QEMU (direct kernel boot): CPU0 starts at the highest
 *     implemented exception level -- EL2 when the machine has
 *     virtualization=on, EL1 otherwise (the boards' default QEMU
 *     command lines).
 *   - Real firmware: the Raspberry Pi 4B VideoCore loader runs its
 *     own stub, which drops from EL3 and enters kernel8.img at EL2
 *     (non-secure, MMU off, caches off, x0 = DTB address -- unused
 *     here).  The stub is benign, but the drop below does not rely
 *     on that: it clears the EL2 trap and interrupt-routing bits
 *     itself.
 *
 * In both cases secondary cores are parked.  When booted at EL3 or
 * EL2 the boot steps down to EL1 (SPSel = 1, DAIF masked, EL1
 * timer/counter access enabled, MMU and data cache off) before
 * continuing; at EL1 it points VBAR_EL1 at the exception
 * vector table (vector.S), clears BSS, then calls the kernel boot
 * entry eas_boot() (kernel/init.c), which sequences board bring-up
 * and kernel initialization.
 *
 * The register save/restore, class handlers and the context-switch
 * exit live in vector.S.
 */

#include "arm64_context.h"
#include <eas/config.h> /* CONFIG_ARM64_FP_SUPPORT */

    .section .text.boot
    .global _start
    .type _start, @function
    .extern __bss_start__
    .extern __bss_end__
    .extern __isr_stack_top__
    .extern g_trap_vector
    .extern eas_boot

_start:
	/* Park secondary cores (MPIDR affinity != 0). */
	mrs x0, mpidr_el1
	ubfx x0, x0, #0, #12
	cbnz x0, park

	/* Set up a valid stack and vector early so any fault during the
	 * EL drop (e.g. an MMIO trap on raspi4b) doesn't cascade into
	 * a double fault with an invalid sp.  These are overwritten once
	 * we reach EL1. */
	ldr x0, =__isr_stack_top__
	mov sp, x0
	mrs x0, CurrentEL
	cmp x0, #0xc
	b.eq 1f
	cmp x0, #0x8
	b.eq 2f
#ifdef CONFIG_ARM64_FP_SUPPORT
	/* The vector saves the FP/SIMD registers from its first
	 * instruction, and the reset CPACR_EL1 traps every access to
	 * them: let the kernel use them before that vector can be taken.
	 * el1_init repeats this for the EL2/EL3 entry paths, which reach
	 * it with everything masked. */
	mrs x0, cpacr_el1
	orr x0, x0, #(0x3 << 20)
	msr cpacr_el1, x0
	isb
#endif
	/* Already at EL1: install the EL1 vector and continue. */
	ldr x0, =g_trap_vector
	msr vbar_el1, x0
	b el1_init
1:	/* EL3: install vector, then drop to EL2. */
	ldr x0, =g_trap_vector
	msr vbar_el3, x0
	b drop_to_el2
2:	/* EL2: install vector, then drop to EL1. */
	ldr x0, =g_trap_vector
	msr vbar_el2, x0
	b drop_to_el1

el1_init:
	/* MMU and data cache off, whatever the boot loader left behind:
	 * the port has no page tables and drives peripherals with plain
	 * loads and stores.  QEMU starts in this state and the Linux-style
	 * boot protocol hands over in it; make it a fact rather than an
	 * assumption.  The instruction cache is left as found -- with the
	 * MMU off it is harmless, and toggling it would force an
	 * invalidation here. */
	mrs x0, sctlr_el1
	bic x0, x0, #(1 << 0) /* M: MMU off */
	bic x0, x0, #(1 << 2) /* C: data cache off */
	msr sctlr_el1, x0
	isb

	/* EL1 entry: use SP_EL1, mask DAIF, install the vector. */
	msr spsel, #1
	msr daifset, #0xF
	ldr x0, =g_trap_vector
	msr vbar_el1, x0

#ifdef CONFIG_ARM64_FP_SUPPORT
	/* Allow FP/SIMD access at EL1 (CPACR_EL1.FPEN = no trap): the
	 * reset value traps every FP/SIMD instruction, and the image uses
	 * those registers -- floating point, but also the SIMD copies and
	 * fills the compiler and newlib generate for integer work.  The
	 * exception frame preserves them (vector.S), and it does so from
	 * the first exception on: this must precede eas_boot(). */
	mrs x0, cpacr_el1
	orr x0, x0, #(0x3 << 20)
	msr cpacr_el1, x0
	isb
#else
	/* FP/SIMD access stays trapped at EL1 (CPACR_EL1.FPEN keeps its
	 * reset value 0): nothing preserves those registers, so the image
	 * is compiled without them (ARM64_FP_SUPPORT).  A prebuilt library
	 * that uses one anyway faults on its first such instruction
	 * instead of corrupting a context -- see the hint in trap.c. */
#endif

	/* Boot / ISR stack. */
	ldr x0, =__isr_stack_top__
	mov sp, x0

	/* Clear BSS. */
	ldr x0, =__bss_start__
	ldr x1, =__bss_end__
1:
	cmp x0, x1
	b.hs 2f
	str xzr, [x0], #8
	b 1b
2:
	/* Poison the ISR stack (TEMP DEBUG: low-canary check per tick).
	 * Must run before any frame is pushed: eas_board_init's own frame
	 * lives at the top of this stack. */
	ldr x0, =__isr_stack_bottom__
	ldr x1, =__isr_stack_top__
	mov x2, #0xabab
	movk x2, #0xabab, lsl #16
3:
	cmp x0, x1
	b.hs 4f
	str x2, [x0], #8
	b 3b
4:
	bl eas_boot

park:
	/* Nobody installs a vector table for a secondary core: mask
	 * everything, so no interrupt can take it into the unknown. */
	msr daifset, #0xF
	wfi
	b park
	.size _start, .-_start

/**
 * EL3 -> EL1 drop: give EL1 access to the generic counter and its
 * two timers (CNTP*, CNTV*; GIC PPI ids 30 and 27) via the EL2
 * control registers, then eret directly to EL1 init.
 */
drop_to_el2:
	/* SCR_EL3.RW=1 so lower ELs run AArch64; NS=1 for non-secure. */
	mov x0, #(1 << 10) | (1 << 0)
	msr scr_el3, x0
	isb
	mrs x0, cnthctl_el2
	orr x0, x0, #0x3 /* EL1PCTEN | EL1PCEN */
	msr cnthctl_el2, x0
	ldr x0, =drop_to_el1
	msr elr_el3, x0
	mov x0, #0x3c9 /* M = EL2h, DAIF masked */
	msr spsr_el3, x0
	eret

/**
 * EL2 -> EL1 drop: give EL1 access to the generic counter and its
 * two timers (CNTP*, CNTV*; GIC PPI ids 30 and 27), leave behind
 * whatever the boot loader may have routed or trapped at EL2, and
 * eret into the EL1 init above with SPSR = EL1h + DAIF masked.
 *
 * The EL2 registers are written whole, not read-modify-written.  On
 * QEMU they hold the architectural reset, where every bit set below
 * is already clear and only the enables matter.  A boot loader is
 * different: a hypervisor-style entry (the Raspberry Pi VideoCore
 * firmware enters the kernel at EL2) can leave IRQ/FIQ/SError
 * routed to EL2, WFI/WFE trapped there, or EL1 timer accesses
 * trapped -- and each makes the EL1 kernel silently lose its
 * tick -- so nothing of the loader's survives.
 */
drop_to_el1:
	/* HCR_EL2: RW = 1 so EL1 runs AArch64, and nothing else.  A
	 * zero elsewhere means no virtualization, no EL2 trap and no
	 * interrupt routed away from EL1 (IMO/FMO/AMO all 0). */
	mov x0, #(1 << 31)
	msr hcr_el2, x0
	isb
	/* CPTR_EL2: no trap on any EL1 coprocessor access -- the
	 * FP/SIMD ones included; CPACR_EL1 (set in el1_init when
	 * ARM64_FP_SUPPORT is on) is what lets the kernel use them --
	 * and none on trace accesses either. */
	mov x0, #0x33ff
	msr cptr_el2, x0
	/* Virtual counter = physical counter. */
	msr cntvoff_el2, xzr
	/* CNTHCTL_EL2: EL1PCTEN | EL1PCEN -- EL1 may read the counter
	 * and drive both timers -- and no other trap (the remaining
	 * bits would trap EL1 accesses to the virtual timer/counter). */
	mov x0, #0x3
	msr cnthctl_el2, x0
	isb
	ldr x0, =el1_init
	msr elr_el2, x0
	mov x0, #0x3c5 /* M = EL1h, DAIF masked */
	msr spsr_el2, x0
	eret

    .section .note.GNU-stack,"",@progbits
