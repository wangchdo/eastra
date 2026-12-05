/*
 * Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
 * SPDX-License-Identifier: Apache-2.0
 */

/**
 * @file
 * @brief Host build stub for the arm64 @c "sysreg.h"
 *
 * The arm64 system-register accessors become recorders, and the
 * barriers and cache maintenance become a counter, so a host test can
 * check what arch/arm64/mmu.c builds and would program.  The test
 * using it supplies the two functions and the counter.
 */

#ifndef ARM64_SYSREG_H
#define ARM64_SYSREG_H

#include <stdint.h>

void eas_host_sysreg_write(const char *name, uint64_t value);
unsigned long long eas_host_sysreg_read(const char *name);

/* How many barriers and cache-maintenance operations ran. */
extern int eas_host_mmu_ops;

#define SYSREG_READ(name)     (eas_host_sysreg_read(#name))
#define SYSREG_WRITE(name, v) (eas_host_sysreg_write(#name, (uint64_t)(v)))
#define ARM64_DSB_SY()        ((void)(eas_host_mmu_ops++))
#define ARM64_DSB_NSH()       ((void)(eas_host_mmu_ops++))
#define ARM64_ISB()           ((void)(eas_host_mmu_ops++))
#define ARM64_TLBI_VMALLE1()  ((void)(eas_host_mmu_ops++))
#define ARM64_IC_IALLU()      ((void)(eas_host_mmu_ops++))

#endif /* ARM64_SYSREG_H */
