# SPDX-License-Identifier: Apache-2.0
cmake_minimum_required(VERSION 3.24)
if(CMAKE_CURRENT_SOURCE_DIR STREQUAL CMAKE_SOURCE_DIR)
    get_filename_component(EAS_BASE_HINT "${CMAKE_CURRENT_SOURCE_DIR}/../../.." ABSOLUTE)
    find_package(Eas REQUIRED HINTS ${EAS_BASE} ${EAS_BASE_HINT} $ENV{EAS_BASE})
    project(tc397_lvgl C ASM)
endif()
eas_library(eas_sample_tc397_lvgl
    SOURCES main.c
    CONFIG SAMPLE_TC397_LVGL
    DEPENDS eas_lvgl
    WHOLE_ARCHIVE
)
if(CONFIG_LVGL)
    target_include_directories(eas_sample_tc397_lvgl PRIVATE
        ${EAS_EXT_LVGL}
        ${EAS_ROOT}/subsys/lvgl
    )
    target_compile_definitions(eas_sample_tc397_lvgl PRIVATE LV_CONF_INCLUDE_SIMPLE)
endif()
