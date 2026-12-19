/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: Apache-2.0
 */



.section .text.boot, "ax", @progbits
.balign 8
.global _boot
_boot:
	disable
	mov     %d2, 0
	mtcr    0xFE00, %d2
	isync


	/* Run boot in interrupt-stack mode (PSW.IS=1, reset default 0xB80) so
	 * boot-time traps and arch_syscall_start() do not reset A10 to ISP
	 * over active boot frames. The first thread RFE loads PSW=0x980.
	 */
	mov     %d2, 0xB80
	mtcr    0xFE04, %d2
	isync

	movh.a  %a10, hi:__tricore_boot_stack_end
	lea     %a10, [%a10]lo:__tricore_boot_stack_end

	/* ISP, BTV and BIV are CPU ENDINIT protected, including on warm entry. */
	jl      tc_cpu_endinit_disable

	movh    %d2, hi:__tricore_boot_stack_end
	addi    %d2, %d2, lo:__tricore_boot_stack_end
	mtcr    0xFE28, %d2
	isync

	movh    %d2, hi:__TRAPTAB_CPU0
	addi    %d2, %d2, lo:__TRAPTAB_CPU0
	/* BTV/BIV are written with the effective vector base address. Some
	 * debuggers display the register field value as base >> 1.
	 */
	dsync
	mtcr    0xFE24, %d2
	isync

	movh    %d2, hi:__INTTAB_CPU0
	addi    %d2, %d2, lo:__INTTAB_CPU0
	dsync
	mtcr    0xFE20, %d2
	isync

	jl      tc_cpu_endinit_enable

	movh.a  %a0, hi:__tricore_csa_start
	lea     %a0, [%a0]lo:__tricore_csa_start
	mov.d   %d4, %a0
	extr.u  %d0, %d4, 6, 16
	extr.u  %d2, %d4, 28, 4
	sh      %d2, %d2, 16
	or      %d0, %d0, %d2
	mov     %d3, %d0

	movh.a  %a1, hi:__tricore_csa_end
	lea     %a1, [%a1]lo:__tricore_csa_end
	lea     %a1, [%a1]-64
	mov.d   %d4, %a1
	extr.u  %d1, %d4, 6, 16
	extr.u  %d2, %d4, 28, 4
	sh      %d2, %d2, 16
	or      %d1, %d1, %d2

.L_csa_loop:
	addi    %d2, %d0, 1
	st.w    [%a0], %d2
	lea     %a0, [%a0]64
	addi    %d0, %d0, 1
	jlt.u   %d0, %d1, .L_csa_loop

	mov     %d2, 0
	st.w    [%a0], %d2

	/* Reserve eight records for the context depletion trap path (end - 512). */
	addi    %d1, %d1, -7
	dsync
	mtcr    0xFE38, %d3
	isync
	dsync
	mtcr    0xFE3C, %d1
	isync

	call    tc_boot

.L_halt:
	debug
	j       .L_halt
