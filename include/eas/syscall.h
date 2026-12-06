/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Syscall numbers and ABI
 *
 * eastra threads run in machine mode, but context switches and
 * kernel services are requested through @c ecall traps so all
 * transitions into "kernel context" go through the single trap vector.
 *
 * ABI:
 *   a7       syscall number (one of EAS_SYS_*)
 *   a0..a5    arguments
 *   a0        return value
 *
 * The @c ecall instruction traps with mcause = CAUSE_MACHINE_ECALL;
 * the trap handler reads a7 to dispatch.  On return mepc points just
 * past the @c ecall, so the caller resumes normally.
 */

#ifndef EAS_SYSCALL_H
#define EAS_SYSCALL_H

#ifdef __cplusplus
extern "C" {
#endif

/** Syscall numbers passed through the trap ABI register (a7 on
 *  RISC-V, x7 on ARM64, r3 on ARMv7-M).  Plain defines rather than
 *  an enum: they name a trap-time register contract, not a C type,
 *  and must stay usable from any context, assembly included.
 */
#define EAS_SYS_YIELD 1 /**< Yield the CPU to the scheduler. */
#define EAS_SYS_START 2 /**< Enter the first thread (from eas_kernel_start). */

#ifdef __cplusplus
}
#endif

#endif /* EAS_SYSCALL_H */
