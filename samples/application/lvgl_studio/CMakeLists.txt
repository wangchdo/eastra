#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

# Dual mode by construction (the apps/ble_demo shape): this
# directory is a standalone build entry
#   cmake -S samples/application/lvgl_studio -B build/lvgl_studio -DBOARD=stm32f407zg-explorer
# (needs -DMANIFEST: the lvgl third-party checkout lives outside
# the platform tree; build.py: --app samples/application/lvgl_studio --ext ..),
# or a module selected with -DMODULES=samples/application/lvgl_studio -- the app
# overrides the board's weak main(), so never pair it with another
# application sample.
cmake_minimum_required(VERSION 3.24)

if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    get_filename_component(EAS_BASE_HINT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    find_package(Eas REQUIRED HINTS ${EAS_BASE} ${EAS_BASE_HINT} $ENV{EAS_BASE})

    project(lvgl_studio C ASM)
endif()

# The SNTP worker calls the platform client (subsys/net/lib);
# net_sntp exists only when its Kconfig gate is on (the sample's
# SNTP feature selects it).
set(studio_deps eas_lvgl eas_audio_card)
if(CONFIG_SNTP)
    list(APPEND studio_deps net_sntp)
endif()

# WHOLE_ARCHIVE: the app registers through weak-main override and
# unreferenced symbols, so the object would be dropped from the
# archive without it.
eas_library(eas_sample_lvgl_studio
    SOURCES
        main.c
        weather.c
        wx_cn_24.c
    CONFIG SAMPLE_LVGL_STUDIO
    DEPENDS ${studio_deps}
    WHOLE_ARCHIVE
)

# The app is an LVGL consumer: same include path and lv_conf.h
# selection as the lvgl library itself -- object layouts follow the
# configuration, so the options must match translation unit for
# translation unit.
if(CONFIG_LVGL)
    target_include_directories(eas_sample_lvgl_studio PRIVATE
        ${EAS_EXT_LVGL}
        ${EAS_ROOT}/subsys/lvgl
    )
    target_compile_definitions(eas_sample_lvgl_studio PRIVATE
        LV_CONF_INCLUDE_SIMPLE
        LV_LVGL_H_INCLUDE_SIMPLE
    )
endif()
