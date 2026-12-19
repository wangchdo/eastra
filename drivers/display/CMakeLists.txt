#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

if(CONFIG_DISPLAY_FSMC_STM32)
    eas_library(eas_display_fsmc_stm32
        SOURCES
            fsmc_lcd_stm32.c
        CONFIG DISPLAY_FSMC_STM32
        DEPENDS eas_kernel
    )
endif()

if(CONFIG_DISPLAY_TC397_TFT)
    eas_library(eas_display_tc397
        SOURCES display_tc397.c
        CONFIG DISPLAY_TC397_TFT
        DEPENDS eas_kernel
    )
endif()
