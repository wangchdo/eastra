#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

# Dual mode by construction (the apps/ble_demo shape): this
# directory is a standalone build entry
#   cmake -S samples/application/bleprph -B build/bleprph -DBOARD=<board>
# (needs -DMANIFEST: the mynewt-nimble third-party checkout lives
# outside the platform tree), or a module selected with
# -DMODULES=samples/application/bleprph -- the sample overrides
# the board's weak main(), so at most one application sample may
# be linked into an image (a second fails the link with a
# duplicate main); never group-expand samples/application.
cmake_minimum_required(VERSION 3.24)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    get_filename_component(EAS_BASE_HINT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    find_package(Eas REQUIRED HINTS ${EAS_BASE} ${EAS_BASE_HINT} $ENV{EAS_BASE})

    project(bleprph C ASM)
endif()

# WHOLE_ARCHIVE: the bt shell command and the weak-main override
# register through linker sections / unreferenced symbols, so the
# object would be dropped from the archive without it.
eas_library(eas_sample_bt_bleprph
    SOURCES
        bleprph.c
        gatt_svc.c
    CONFIG SAMPLE_BT_BLEPRPH
    DEPENDS eas_bluetooth
    WHOLE_ARCHIVE
)

if(CONFIG_SAMPLE_BT_BLEPRPH)
    target_include_directories(eas_sample_bt_bleprph PRIVATE
        ${EAS_BT_NIMBLE_INCLUDE}
    )
endif()
