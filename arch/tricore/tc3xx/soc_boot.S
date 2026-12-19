/*
 * Copyright (c) 2026
 *
 * SPDX-License-Identifier: Apache-2.0
 */


#define TC3XX_SCU_WDTCPU0_CON0 0xF003624C


.section .text.tc_cpu_endinit_disable, "ax", @progbits
.balign 4
.global tc_cpu_endinit_disable
tc_cpu_endinit_disable:
	movh.a  %a15, hi:TC3XX_SCU_WDTCPU0_CON0
	lea     %a15, [%a15]lo:TC3XX_SCU_WDTCPU0_CON0
	ld.w    %d15, [%a15]
	xor     %d15, %d15, 0xFC
	insert  %d15, %d15, 1, 0, 2
	st.w    [%a15], %d15
	insert  %d15, %d15, 2, 0, 2
	st.w    [%a15], %d15
	dsync
	ji      %a11

.section .text.tc_cpu_endinit_enable, "ax", @progbits
.balign 4
.global tc_cpu_endinit_enable
tc_cpu_endinit_enable:
	movh.a  %a15, hi:TC3XX_SCU_WDTCPU0_CON0
	lea     %a15, [%a15]lo:TC3XX_SCU_WDTCPU0_CON0
	ld.w    %d15, [%a15]
	xor     %d15, %d15, 0xFC
	insert  %d15, %d15, 1, 0, 2
	st.w    [%a15], %d15
	insert  %d15, %d15, 3, 0, 2
	st.w    [%a15], %d15
	dsync
	ji      %a11
