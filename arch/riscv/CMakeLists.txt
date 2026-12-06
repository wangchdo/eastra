#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

eas_library(eas_arch
    SOURCES
        head.S
        trap_vector.S
        trap.c
        clint.c
        plic.c
        thread.c
        irq.c
        syscall.c
        cpu_idle.c
        timer.c
    CONFIG ARCH_RISCV
)
target_include_directories(eas_arch PRIVATE ${EAS_ROOT}/kernel)

# The port saves no FP registers across a context switch, so it can
# only run the soft-float ABI -- what -mfloat-abi=soft gives the
# Cortex-M port, and ARM64_FP_SUPPORT=n the arm64 one.  The two
# Kconfig strings are free text: catch a hard-float choice here rather
# than let floating-point state be corrupted at run time.
if(CONFIG_ARCH_RISCV_MABI MATCHES "[fd]$" OR
   CONFIG_ARCH_RISCV_MARCH MATCHES "^rv[0-9]+[a-z]*[dfg]")
    message(FATAL_ERROR
        "The RISC-V port does not save the FP registers, so it needs the\n"
        "soft-float ABI.  CONFIG_ARCH_RISCV_MARCH=\"${CONFIG_ARCH_RISCV_MARCH}\"\n"
        "and CONFIG_ARCH_RISCV_MABI=\"${CONFIG_ARCH_RISCV_MABI}\" let code use\n"
        "them (g stands for imafd).  Keep f, d and g out of -march and the\n"
        "ABI at ilp32/lp64; floating point still works through the\n"
        "soft-float library (printk's %f does).")
endif()
