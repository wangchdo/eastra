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

# The kernel's own code never uses the FP/SIMD registers, and
# -mgeneral-regs-only turns that into a compile-time rule: a
# floating-point type is an error in kernel/ and arch/arm64 however
# the rest of the image is built.  What the kernel calls is covered
# the other way -- the exception frame preserves those registers
# (vector.S), which newlib's memset() does use.
target_compile_options(eas_kernel PRIVATE $<$<COMPILE_LANGUAGE:C>:-mgeneral-regs-only>)
target_compile_options(eas_arch PRIVATE $<$<COMPILE_LANGUAGE:C>:-mgeneral-regs-only>)

# With ARM64_FP_SUPPORT off nothing preserves the FP/SIMD registers, and
# a prebuilt libc may well use them: the Arm GNU toolchain's newlib does,
# in memset(), strlen() and friends.  Such an image stops on its first
# such call (FP/SIMD access is trapped, see head.S).  Say so here rather
# than on the board.
if(NOT CONFIG_ARM64_FP_SUPPORT AND CONFIG_LIBC_EXTERNAL)
    message(WARNING
        "ARM64_FP_SUPPORT is off with an external libc: newlib's memset()/strlen() "
        "use the FP/SIMD registers, so the image will stop on its first call to "
        "them.  Select the built-in libc (LIBC_EAS), or keep ARM64_FP_SUPPORT on.")
endif()
