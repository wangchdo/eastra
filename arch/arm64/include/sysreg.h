/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief AArch64 system register accessors
 *
 * Thin MSR/MRS wrappers plus the system register fields the port
 * cares about (exception state, DAIF interrupt masking, the generic
 * timer, VBAR, CurrentEL, MPIDR).
 */

#ifndef ARM64_SYSREG_H
#define ARM64_SYSREG_H

#include <stdint.h>

#define SYSREG_READ(name)                                     \
	({                                                    \
		uint64_t v;                                   \
		__asm__ volatile("mrs %0, " #name : "=r"(v)); \
		v;                                            \
	})

#define SYSREG_WRITE(name, v) ({ __asm__ volatile("msr " #name ", %0" : : "r"(v) : "memory"); })

#define ARM64_CURRENTEL_GET()                        \
	({                                           \
		uint64_t v = SYSREG_READ(CurrentEL); \
		v >> 2; /* EL in bits [3:2] */       \
	})

/** DAIF interrupt mask bits (PSTATE). */
#define ARM64_DAIF_D   (1u << 9)
#define ARM64_DAIF_A   (1u << 8)
#define ARM64_DAIF_I   (1u << 7)
#define ARM64_DAIF_F   (1u << 6)
#define ARM64_DAIF_ALL (ARM64_DAIF_D | ARM64_DAIF_A | ARM64_DAIF_I | ARM64_DAIF_F)

#define ARM64_DAIF_GET()      ((unsigned int)SYSREG_READ(DAIF))
#define ARM64_DAIF_MASK_ALL() __asm__ volatile("msr daifset, #0xF" ::: "memory")
#define ARM64_DAIF_UNMASK_I() __asm__ volatile("msr daifclr, #2" ::: "memory")

/** Context synchronization barrier. */
#define ARM64_ISB() __asm__ volatile("isb" ::: "memory")

/** Full system data synchronization barrier. */
#define ARM64_DSB_SY() __asm__ volatile("dsb sy" ::: "memory")

/** Data synchronization barrier, non-shareable domain: waits for the
 *  TLB and cache maintenance issued before it to complete on this PE. */
#define ARM64_DSB_NSH() __asm__ volatile("dsb nsh" ::: "memory")

/** Invalidate every EL0/EL1 translation this PE holds -- after the
 *  tables behind TTBR0_EL1 have been (re)written, before they are
 *  first used. */
#define ARM64_TLBI_VMALLE1() __asm__ volatile("tlbi vmalle1" ::: "memory")

/** Invalidate this PE's entire instruction cache. */
#define ARM64_IC_IALLU() __asm__ volatile("ic iallu" ::: "memory")

/** SPSR_EL1 bits for the initial thread frame. */
#define ARM64_SPSR_EL1H   0x5u  /* M = EL1h (SP_EL1)          */
#define ARM64_SPSR_DAIF_I 0x80u /* I bit: irq masked on eret  */

/** ESR_EL1: exception class (EC) in bits [31:26]. */
#define ARM64_ESR_EC(esr)    (((esr) >> 26) & 0x3Fu)
#define ARM64_EC_UNKNOWN     0x00u
#define ARM64_EC_SVC_AARCH64 0x15u

#endif /* ARM64_SYSREG_H */
