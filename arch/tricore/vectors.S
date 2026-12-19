/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: Apache-2.0
 */



.section .text, "ax", @progbits
.balign 4
__tricore_default_trap:
	call    tc_fatal
	debug
	j       __tricore_default_trap

.macro TRAP_ENTRY name, class
.balign 4
\name:
	svlcx
	mov     %d4, \class
	mov     %d5, %d15
	j       __tricore_default_trap
.endm

TRAP_ENTRY __tricore_class0_trap, 0
TRAP_ENTRY __tricore_class1_trap, 1
TRAP_ENTRY __tricore_class2_trap, 2

.balign 4
__tricore_fcu_trap:
	/* FCX is empty: neither CALL nor SVLCX is safe here. */
	debug
	j       __tricore_fcu_trap

.balign 4
__tricore_class3_trap:
	jeq     %d15, 4, __tricore_fcu_trap
	svlcx
	mov     %d4, 3
	mov     %d5, %d15
	j       __tricore_default_trap

TRAP_ENTRY __tricore_class4_trap, 4
TRAP_ENTRY __tricore_class5_trap, 5
TRAP_ENTRY __tricore_class7_trap, 7

.balign 4
__tricore_syscall_trap:
	/* Preserve D4 before using it for the handler argument. */
	svlcx
	dsync
	mfcr    %d4, 0xFE00
	call    tc_syscall_handler
	dsync
	mtcr    0xFE00, %d2
	isync
	dsync
	rslcx
	rfe

.balign 4
__tricore_irq_vector:
	svlcx
	dsync
	mfcr    %d4, 0xFE00
	call    tc_irq_handler
	dsync
	mtcr    0xFE00, %d2
	isync
	dsync
	rslcx
	rfe

.section .traptab_cpu0, "ax", @progbits
.balign 256
__tricore_trap_table:
	j       __tricore_class0_trap
	.balign 32
	j       __tricore_class1_trap
	.balign 32
	j       __tricore_class2_trap
	.balign 32
	j       __tricore_class3_trap
	.balign 32
	j       __tricore_class4_trap
	.balign 32
	j       __tricore_class5_trap
	.balign 32
	j       __tricore_syscall_trap
	.balign 32
	j       __tricore_class7_trap
	.balign 32

.section .inttab_cpu0, "ax", @progbits
.balign 8192
__tricore_int_table:
.rept 256
	j       __tricore_irq_vector
	.balign 32
.endr
