#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

eas_library(eas_arch
    SOURCES
        head.S
        vector.S
        trap.c
        irq.c
        timer.c
        gic.c
        syscall.c
        thread.c
        cpu_idle.c
        mmu.c
    CONFIG ARCH_ARM64
)
target_include_directories(eas_arch PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${EAS_ROOT}/kernel
)
