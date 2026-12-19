#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

eas_library(eas_serial
    SOURCES
        uart.c
    CONFIG SERIAL
)

if(CONFIG_UART_16550)
    target_sources(eas_serial PRIVATE uart_16550.c)
endif()

if(CONFIG_UART_PL011)
    target_sources(eas_serial PRIVATE uart_pl011.c)
endif()

if(CONFIG_UART_STM32)
    target_sources(eas_serial PRIVATE uart_stm32.c)
endif()

if(CONFIG_UART_NRFX)
    target_sources(eas_serial PRIVATE uart_nrfx.c)
endif()

if(CONFIG_UART_TC3XX)
    target_sources(eas_serial PRIVATE uart_tc3xx.c)
endif()
