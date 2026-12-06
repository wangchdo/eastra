#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

eas_library(eas_intc_gic_v2
    SOURCES
        gic_v2.c
    CONFIG INTC_GIC_V2
)

eas_library(eas_intc_plic_sifive
    SOURCES
        plic_sifive.c
    CONFIG INTC_PLIC_SIFIVE
)
