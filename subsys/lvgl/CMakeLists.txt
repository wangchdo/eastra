#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#
# LVGL port + the pinned upstream sources, compiled in place from
# the external content root (the fatfs/nimble integration pattern).
#

if(CONFIG_LVGL AND NOT EAS_EXT_LVGL)
    message(FATAL_ERROR
        "CONFIG_LVGL needs the external LVGL sources.  Configure with "
        "-DEAS_EXTERNAL_ROOT (or MANIFEST) whose manifest.yaml provides "
        "EAS_EXT_LVGL to the lvgl checkout (see cmake/external.cmake), "
        "or add an lvgl entry to the manifest and fetch it with "
        "scripts/external/repos.py.")
endif()

set(EAS_LVGL_ROOT ${EAS_EXT_LVGL})

# The file-font port (font_file.c) wraps the VFS (<eas/fs/fs.h>) into
# an lv_fs driver; it only exists when the FAT volume does.
set(EAS_LVGL_FONT_FILE_SRCS "")
set(EAS_LVGL_FONT_FILE_DEPS "")
if(CONFIG_FS_FATFS)
    list(APPEND EAS_LVGL_FONT_FILE_SRCS font_file.c)
    list(APPEND EAS_LVGL_FONT_FILE_DEPS eas_fs eas_fs_fatfs)
endif()

eas_library(eas_lvgl
    SOURCES
        lv_port.c
        ${EAS_LVGL_FONT_FILE_SRCS}
    CONFIG LVGL
    DEPENDS eas_kernel ${EAS_LVGL_FONT_FILE_DEPS}
)

# Everything below needs the checkout and is pointless (and on the
# very first configure pass, premature) without the config on --
# like fatfs, only the library skeleton above runs unconditionally.
if(CONFIG_LVGL)

    # The freestanding subset of the upstream tree: everything that
    # is self-gating through lv_conf.h, nothing that needs a host
    # OS or a GPU SDK (draw/nxp, draw/vg_lite, draw/nanovg, ...,
    # src/drivers, optional src/libs, demos and the per-OS osal/stdlib
    # backends stay out -- LV_OS_NONE compiles the osal entries to
    # empty translation units).
    file(GLOB EAS_LVGL_SRCS
        ${EAS_LVGL_ROOT}/src/*.c
        ${EAS_LVGL_ROOT}/src/core/*.c
        ${EAS_LVGL_ROOT}/src/display/*.c
        ${EAS_LVGL_ROOT}/src/draw/*.c
        ${EAS_LVGL_ROOT}/src/draw/convert/*.c
        ${EAS_LVGL_ROOT}/src/draw/sw/*.c
        ${EAS_LVGL_ROOT}/src/draw/sw/blend/*.c
        ${EAS_LVGL_ROOT}/src/font/*.c
        ${EAS_LVGL_ROOT}/src/font/binfont_loader/*.c
        ${EAS_LVGL_ROOT}/src/font/fmt_txt/*.c
        ${EAS_LVGL_ROOT}/src/image/*.c
        ${EAS_LVGL_ROOT}/src/indev/*.c
        ${EAS_LVGL_ROOT}/src/layouts/*.c
        ${EAS_LVGL_ROOT}/src/layouts/*/*.c
        # lv_init() always registers the built-in binary image decoder.
        ${EAS_LVGL_ROOT}/src/libs/bin_decoder/*.c
        ${EAS_LVGL_ROOT}/src/misc/*.c
        ${EAS_LVGL_ROOT}/src/osal/*.c
        ${EAS_LVGL_ROOT}/src/stdlib/*.c
        ${EAS_LVGL_ROOT}/src/stdlib/builtin/*.c
        ${EAS_LVGL_ROOT}/src/tick/*.c
        ${EAS_LVGL_ROOT}/src/themes/*.c
        ${EAS_LVGL_ROOT}/src/themes/*/*.c
        ${EAS_LVGL_ROOT}/src/widgets/*.c
        ${EAS_LVGL_ROOT}/src/widgets/*/*.c
    )
    # The cache classes/instances and the fs abstraction nest one
    # level deeper and are self-gating (LV_CACHE_DEF_SIZE,
    # LV_USE_FS_*): take them whole.
    file(GLOB_RECURSE EAS_LVGL_CACHE_SRCS
        ${EAS_LVGL_ROOT}/src/misc/cache/*.c
        ${EAS_LVGL_ROOT}/src/fs/*.c
    )
    list(APPEND EAS_LVGL_SRCS ${EAS_LVGL_CACHE_SRCS})

    target_sources(eas_lvgl PRIVATE ${EAS_LVGL_SRCS})

    # Public surface: the root lvgl.h plus this directory's
    # lv_conf.h, selected through LV_CONF_INCLUDE_SIMPLE (see
    # upstream lv_conf_internal.h).
    target_include_directories(eas_lvgl PUBLIC
        ${EAS_LVGL_ROOT}
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    target_compile_definitions(eas_lvgl PUBLIC LV_CONF_INCLUDE_SIMPLE)

    # Upstream code is not warning-clean under this tree's -Wall
    # -Wextra -Werror; silence warnings for the pristine checkout
    # only (the port's lv_port.c keeps the full checks).
    set_source_files_properties(${EAS_LVGL_SRCS} PROPERTIES
        COMPILE_OPTIONS "-w"
    )

endif()
