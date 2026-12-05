#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

# Dual mode by construction (the apps/ble_demo shape): this
# directory is a standalone build entry
#   cmake -S samples/application/hello -B build/hello -DBOARD=<board> -GNinja
# (EAS_BASE defaults to the platform checkout this sample lives
# in; -D / environment overrides win), or a module selected with
# -DMODULES=samples/application/hello -- the sample overrides
# the board's weak main(), so at most one application sample may
# be linked into an image (a second fails the link with a
# duplicate main); never group-expand samples/application.
cmake_minimum_required(VERSION 3.24)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    get_filename_component(EAS_BASE_HINT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    find_package(Eas REQUIRED HINTS ${EAS_BASE} ${EAS_BASE_HINT} $ENV{EAS_BASE})

    project(hello C ASM)
endif()

# WHOLE_ARCHIVE: the weak-main override is an unreferenced symbol,
# so the object would be dropped from the archive without it.
eas_library(eas_sample_hello
    SOURCES
        main.c
    CONFIG SAMPLE_HELLO
    DEPENDS eas_kernel
    WHOLE_ARCHIVE
)
