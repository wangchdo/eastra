# SPDX-License-Identifier: Apache-2.0
eas_library(eas_arch
    SOURCES head.S vectors.S boot.c trap.c irq.c timer.c
        tc3xx/soc.c tc3xx/soc_boot.S
    CONFIG ARCH_TRICORE
    WHOLE_ARCHIVE
)
target_include_directories(eas_arch PRIVATE ${EAS_ROOT}/kernel)
