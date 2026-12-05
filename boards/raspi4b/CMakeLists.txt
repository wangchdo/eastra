#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#
eas_library(eas_board
    SOURCES
        system.c
        main.c
    CONFIG BOARD_RASPI4B
)
target_include_directories(eas_board PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}/include
)

# SD-card boot image: the VideoCore firmware loads kernel8.img at
# CONFIG_RAM_BASE (0x80000) and enters it there, so a flat binary
# copied from the ELF's load segments is exactly what the card needs.
# A custom target (not a POST_BUILD on the ELF) because the ELF is
# declared at the top level after this subdirectory is processed.
add_custom_target(kernel8 ALL
    COMMAND ${CMAKE_OBJCOPY} -O binary ${EAS_ELF_TARGET} kernel8.img
    WORKING_DIRECTORY ${CMAKE_BINARY_DIR}
    DEPENDS ${EAS_ELF_TARGET}
    COMMENT "Generating kernel8.img"
)
