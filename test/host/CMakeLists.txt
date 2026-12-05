# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#
# Host-side test suite for eastra.
#
# Usage:
#   mkdir -p build && cd build
#   cmake ..
#   make
#   ctest --output-on-failure
#
# Or run a single test binary directly, e.g.:
#   ./test_ringbuf

cmake_minimum_required(VERSION 3.13)

# Repository root (one level above test/)
set(EAS_ROOT ${CMAKE_CURRENT_SOURCE_DIR}/../..)

# ---- Kconfig ---------------------------------------------------------
# Generate include/generated/autoconf.h from test/host/host_defconfig
# so the kernel/heap sources compiled here see the same CONFIG_* macros
# as the target build.  No BOARD/ARCH is set: the root Kconfig's
# osource lines for boards/ and arch/ become no-ops, leaving only the
# kernel/lib/subsys/test symbols (all of which carry Kconfig defaults).
find_package(Python3 REQUIRED COMPONENTS Interpreter)

set(EAS_HOST_DOTCONFIG  ${CMAKE_BINARY_DIR}/.config)
set(EAS_HOST_AUTOCONF_H ${CMAKE_BINARY_DIR}/include/generated/autoconf.h)
set(EAS_HOST_DEFCONFIG  ${CMAKE_CURRENT_SOURCE_DIR}/host_defconfig)
set(EAS_KCONFIG_SCRIPT  ${EAS_ROOT}/scripts/kconfig/run_kconfig.py)

file(GLOB_RECURSE EAS_KCONFIG_FILES
    ${EAS_ROOT}/Kconfig
    ${EAS_ROOT}/*/Kconfig
    ${EAS_ROOT}/*/*/Kconfig
    ${EAS_ROOT}/*/*/*/Kconfig
    ${EAS_ROOT}/Kconfig.*
    ${EAS_ROOT}/*/Kconfig.*
    ${EAS_ROOT}/*/*/Kconfig.*
    ${EAS_ROOT}/*/*/*/Kconfig.*
)

add_custom_command(
    OUTPUT ${EAS_HOST_AUTOCONF_H}
    # VERBATIM: the empty board/arch/soc arguments must be passed as
    # empty strings -- without it CMake drops them and run_kconfig.py
    # sees too few argv entries.
    COMMAND ${Python3_EXECUTABLE} ${EAS_KCONFIG_SCRIPT}
            ${EAS_ROOT} "" "" "" ${EAS_ROOT}/Kconfig
            ${EAS_HOST_DEFCONFIG} ${EAS_HOST_DOTCONFIG}
            ${EAS_HOST_AUTOCONF_H} ${CMAKE_BINARY_DIR}/eas_kconfig.cmake
    VERBATIM
    DEPENDS ${EAS_KCONFIG_FILES} ${EAS_KCONFIG_SCRIPT} ${EAS_HOST_DEFCONFIG}
    COMMENT "Kconfig (host tests): generating autoconf.h"
)
add_custom_target(eas_host_kconfig DEPENDS ${EAS_HOST_AUTOCONF_H})

# First configure run: generate now so CONFIG_* is visible below.
if(NOT EXISTS ${EAS_HOST_AUTOCONF_H})
    execute_process(
        COMMAND ${Python3_EXECUTABLE} ${EAS_KCONFIG_SCRIPT}
                ${EAS_ROOT} "" "" "" ${EAS_ROOT}/Kconfig
                ${EAS_HOST_DEFCONFIG} ${EAS_HOST_DOTCONFIG}
                ${EAS_HOST_AUTOCONF_H} ${CMAKE_BINARY_DIR}/eas_kconfig.cmake
        RESULT_VARIABLE _kconfig_rc
    )
    if(NOT _kconfig_rc EQUAL 0)
        message(FATAL_ERROR "kconfiglib run failed")
    endif()
endif()

project(eastra_tests C)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_compile_options(-Wall -Wextra -Werror -g -O0)

include_directories(
    ${EAS_ROOT}/include
    ${EAS_ROOT}/lib/libc/eas/include
    ${EAS_ROOT}/kernel
    ${CMAKE_CURRENT_SOURCE_DIR}/include
    ${CMAKE_BINARY_DIR}/include          # generated/autoconf.h
)

enable_testing()

# --- test_string ------------------------------------------------------------
add_executable(test_string
    ${CMAKE_CURRENT_SOURCE_DIR}/test_string.c
    ${EAS_ROOT}/lib/libc/eas/source/string/mem.c
    ${EAS_ROOT}/lib/libc/eas/source/string/str.c
)
add_test(NAME test_string COMMAND test_string)

# --- test_heap --------------------------------------------------------------
add_executable(test_heap
    ${CMAKE_CURRENT_SOURCE_DIR}/test_heap.c
    ${EAS_ROOT}/lib/heap/heap_init.c
    ${EAS_ROOT}/lib/heap/heap_malloc.c
    ${EAS_ROOT}/lib/heap/heap_free.c
    ${EAS_ROOT}/lib/heap/heap_extra.c
    ${EAS_ROOT}/lib/heap/heap_info.c
)
add_test(NAME test_heap COMMAND test_heap)

# --- test_ringbuf -----------------------------------------------------------
add_executable(test_ringbuf
    ${CMAKE_CURRENT_SOURCE_DIR}/test_ringbuf.c
    ${EAS_ROOT}/lib/utils/ringbuf.c
)
add_test(NAME test_ringbuf COMMAND test_ringbuf)

# --- test_mlist -------------------------------------------------------------
add_executable(test_mlist ${CMAKE_CURRENT_SOURCE_DIR}/test_mlist.c)
add_test(NAME test_mlist COMMAND test_mlist)

# --- test_dlist -------------------------------------------------------------
add_executable(test_dlist ${CMAKE_CURRENT_SOURCE_DIR}/test_dlist.c)
add_test(NAME test_dlist COMMAND test_dlist)

# --- test_slist -------------------------------------------------------------
add_executable(test_slist ${CMAKE_CURRENT_SOURCE_DIR}/test_slist.c)
add_test(NAME test_slist COMMAND test_slist)

# --- test_thread ------------------------------------------------------------
# (mutex.c: thread.c's exit/delete path calls eas_mutex_force_release)
add_executable(test_thread
    ${CMAKE_CURRENT_SOURCE_DIR}/test_thread.c
    ${EAS_ROOT}/kernel/thread.c
    ${EAS_ROOT}/kernel/mm.c
    ${EAS_ROOT}/kernel/sched.c
    ${EAS_ROOT}/kernel/clock.c
    ${EAS_ROOT}/kernel/timer.c
    ${EAS_ROOT}/kernel/init.c
    ${EAS_ROOT}/kernel/irq.c
    ${EAS_ROOT}/test/host/arch_stub.c
    ${EAS_ROOT}/kernel/sem.c
    ${EAS_ROOT}/kernel/mutex.c
    ${EAS_ROOT}/lib/heap/heap_init.c
    ${EAS_ROOT}/lib/heap/heap_malloc.c
    ${EAS_ROOT}/lib/heap/heap_free.c
    ${EAS_ROOT}/lib/heap/heap_extra.c
    ${EAS_ROOT}/lib/heap/heap_info.c
)
add_test(NAME test_thread COMMAND test_thread)

# --- test_sem ---------------------------------------------------------------
add_executable(test_sem
    ${CMAKE_CURRENT_SOURCE_DIR}/test_sem.c
    ${EAS_ROOT}/kernel/thread.c
    ${EAS_ROOT}/kernel/mm.c
    ${EAS_ROOT}/kernel/sched.c
    ${EAS_ROOT}/kernel/clock.c
    ${EAS_ROOT}/kernel/timer.c
    ${EAS_ROOT}/kernel/init.c
    ${EAS_ROOT}/kernel/irq.c
    ${EAS_ROOT}/test/host/arch_stub.c
    ${EAS_ROOT}/kernel/sem.c
    ${EAS_ROOT}/lib/heap/heap_init.c
    ${EAS_ROOT}/lib/heap/heap_malloc.c
    ${EAS_ROOT}/lib/heap/heap_free.c
    ${EAS_ROOT}/lib/heap/heap_extra.c
    ${EAS_ROOT}/lib/heap/heap_info.c
)
add_test(NAME test_sem COMMAND test_sem)

# --- test_mutex -------------------------------------------------------------
add_executable(test_mutex
    ${CMAKE_CURRENT_SOURCE_DIR}/test_mutex.c
    ${EAS_ROOT}/kernel/thread.c
    ${EAS_ROOT}/kernel/mm.c
    ${EAS_ROOT}/kernel/sched.c
    ${EAS_ROOT}/kernel/clock.c
    ${EAS_ROOT}/kernel/timer.c
    ${EAS_ROOT}/kernel/init.c
    ${EAS_ROOT}/kernel/irq.c
    ${EAS_ROOT}/test/host/arch_stub.c
    ${EAS_ROOT}/kernel/sem.c
    ${EAS_ROOT}/kernel/mutex.c
    ${EAS_ROOT}/lib/heap/heap_init.c
    ${EAS_ROOT}/lib/heap/heap_malloc.c
    ${EAS_ROOT}/lib/heap/heap_free.c
    ${EAS_ROOT}/lib/heap/heap_extra.c
    ${EAS_ROOT}/lib/heap/heap_info.c
)
add_test(NAME test_mutex COMMAND test_mutex)

# --- test_event -------------------------------------------------------------
add_executable(test_event
    ${CMAKE_CURRENT_SOURCE_DIR}/test_event.c
    ${EAS_ROOT}/kernel/thread.c
    ${EAS_ROOT}/kernel/mm.c
    ${EAS_ROOT}/kernel/sched.c
    ${EAS_ROOT}/kernel/clock.c
    ${EAS_ROOT}/kernel/timer.c
    ${EAS_ROOT}/kernel/init.c
    ${EAS_ROOT}/kernel/irq.c
    ${EAS_ROOT}/test/host/arch_stub.c
    ${EAS_ROOT}/kernel/sem.c
    ${EAS_ROOT}/kernel/mutex.c
    ${EAS_ROOT}/kernel/event.c
    ${EAS_ROOT}/lib/heap/heap_init.c
    ${EAS_ROOT}/lib/heap/heap_malloc.c
    ${EAS_ROOT}/lib/heap/heap_free.c
    ${EAS_ROOT}/lib/heap/heap_extra.c
    ${EAS_ROOT}/lib/heap/heap_info.c
)
add_test(NAME test_event COMMAND test_event)

# --- test_msgq --------------------------------------------------------------
add_executable(test_msgq
    ${CMAKE_CURRENT_SOURCE_DIR}/test_msgq.c
    ${EAS_ROOT}/kernel/thread.c
    ${EAS_ROOT}/kernel/mm.c
    ${EAS_ROOT}/kernel/sched.c
    ${EAS_ROOT}/kernel/clock.c
    ${EAS_ROOT}/kernel/timer.c
    ${EAS_ROOT}/kernel/init.c
    ${EAS_ROOT}/kernel/irq.c
    ${EAS_ROOT}/test/host/arch_stub.c
    ${EAS_ROOT}/kernel/sem.c
    ${EAS_ROOT}/kernel/msgq.c
    ${EAS_ROOT}/lib/heap/heap_init.c
    ${EAS_ROOT}/lib/heap/heap_malloc.c
    ${EAS_ROOT}/lib/heap/heap_free.c
    ${EAS_ROOT}/lib/heap/heap_extra.c
    ${EAS_ROOT}/lib/heap/heap_info.c
)
add_test(NAME test_msgq COMMAND test_msgq)

# --- test_arm64_mmu ---------------------------------------------------------
# arch/arm64/mmu.c derives its tables from CONFIG_RAM_BASE/SIZE alone, which
# the host configuration does not define: each memory layout below is a
# separate build of the test with those values on the command line.
function(add_arm64_mmu_test name ram_base ram_size)
    add_executable(${name} ${CMAKE_CURRENT_SOURCE_DIR}/test_arm64_mmu.c)
    # After the global include path, so the host stubs win over the arm64
    # headers of the same name.
    target_include_directories(${name} PRIVATE ${EAS_ROOT}/arch/arm64/include)
    target_compile_definitions(${name} PRIVATE
        CONFIG_ARM64_MMU=1
        CONFIG_RAM_BASE=${ram_base}
        CONFIG_RAM_SIZE=${ram_size}
    )
    add_dependencies(${name} eas_host_kconfig)
    add_test(NAME ${name} COMMAND ${name})
endfunction()

# BCM2711: 947 MB from 0x80000, inside the first gigabyte.
add_arm64_mmu_test(test_arm64_mmu_pi 0x80000 992477184)
# QEMU virt: 128 MB from 1 GB, the first gigabyte left to devices.
add_arm64_mmu_test(test_arm64_mmu_virt 0x40000000 0x8000000)
# RAM straddling a 1 GB boundary: two level-2 tables.
add_arm64_mmu_test(test_arm64_mmu_split 0x3FF00000 0x400000)

# Ensure the Kconfig-generated autoconf.h is built before any test
# target compiles (the kernel/heap sources include <eas/config.h>).
foreach(_t test_string test_heap test_ringbuf test_mlist test_dlist
             test_slist test_thread test_sem test_mutex test_event
             test_msgq)
    add_dependencies(${_t} eas_host_kconfig)
endforeach()
