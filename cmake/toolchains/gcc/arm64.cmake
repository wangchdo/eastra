#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

# Cross-compilation toolchain file for bare-metal AArch64 targets
# using GNU GCC.  Selected automatically when BOARD is set and the
# board's ARCH is arm64.
#
# Prefer the distro Linux-target cross toolchain (aarch64-linux-gnu-);
# fall back to the Arm GNU bare-metal toolchain (aarch64-none-elf-),
# which is the usual install on Windows/macOS hosts.  Both link the
# freestanding image the same way.
#
# Loaded by project() -- must not create targets.  Arch flags are
# fixed for the port: ARMv8-A, with the FP/SIMD registers allowed
# unless ARM64_FP_SUPPORT is off (see the note at the end of this
# file).

set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR aarch64)

# Select the cross-compiler prefix: the distro aarch64-linux-gnu-
# toolchain when present, otherwise the Arm GNU aarch64-none-elf-
# toolchain (found by name so CMake resolves the host-specific
# suffix, e.g. .exe on Windows, via its own PATH search).
find_program(EAS_AARCH64_LINUX_GCC aarch64-linux-gnu-gcc)
if(EAS_AARCH64_LINUX_GCC)
    set(EAS_AARCH64_PREFIX aarch64-linux-gnu-)
else()
    find_program(EAS_AARCH64_NONE_ELF_GCC aarch64-none-elf-gcc)
    if(NOT EAS_AARCH64_NONE_ELF_GCC)
        message(FATAL_ERROR
            "No AArch64 cross-compiler found.  Install either the distro\n"
            "aarch64-linux-gnu-gcc toolchain or the Arm GNU Toolchain\n"
            "(aarch64-none-elf-gcc) and put it on PATH.")
    endif()
    set(EAS_AARCH64_PREFIX aarch64-none-elf-)
endif()

set(CROSS_COMPILE ${EAS_AARCH64_PREFIX} CACHE STRING "Cross toolchain prefix")

set(CMAKE_C_COMPILER   ${CROSS_COMPILE}gcc)
set(CMAKE_ASM_COMPILER ${CROSS_COMPILE}gcc)
set(CMAKE_OBJCOPY      ${CROSS_COMPILE}objcopy)
set(CMAKE_OBJDUMP      ${CROSS_COMPILE}objdump)
set(CMAKE_NM           ${CROSS_COMPILE}nm)

# Freestanding target: static linking only.
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)

set(CMAKE_LINK_LIBRARY_USING_WHOLE_ARCHIVE
    "LINKER:--whole-archive"
    "<LINK_ITEM>"
    "LINKER:--no-whole-archive")
set(CMAKE_LINK_LIBRARY_USING_WHOLE_ARCHIVE_SUPPORTED TRUE)

# -mgeneral-regs-only keeps compiled code off the FP/SIMD registers.
# The image as a whole gets it only when ARM64_FP_SUPPORT is off:
# nothing then preserves those registers across a context switch.
# kernel/ and arch/arm64 always get it, per target
# (arch/arm64/CMakeLists.txt).
if(NOT CONFIG_ARM64_FP_SUPPORT)
    list(APPEND EAS_ARCH_CFLAGS -mgeneral-regs-only)
endif()

#
# -fno-pie / -no-pie: distro cross-gcc defaults to PIE, which directs
# address-taken symbol accesses through the GOT and would need a
# dynamically-relocated image; the bare-metal link is static.
# -fno-asynchronous-unwind-tables: aarch64 gcc emits allocatable
# .eh_frame by default; as an unmapped section it would be placed by
# the linker on top of the boot/ISR stack area carved out of RAM.
list(APPEND EAS_ARCH_CFLAGS
    -march=armv8-a
    -fno-pie
    -fno-asynchronous-unwind-tables
)
list(APPEND EAS_ARCH_LDFLAGS
    -no-pie
    # Distro ld emits a .note.gnu.build-id by default; the note lands
    # as an orphan section ahead of .text.boot and mangles the
    # program headers (two overlapping LOAD segments at RAM base).
    -Wl,--build-id=none
)

