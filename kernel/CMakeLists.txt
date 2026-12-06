#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#

eas_library(eas_kernel
    SOURCES
        init.c
        sched.c
        thread.c
        clock.c
        irq.c
        sem.c
        mutex.c
        event.c
        timer.c
        msgq.c
        fatal.c
)
# EAS_TARGET enables the target-only boot code in init.c (eas_boot,
# which references board hooks and linker-provided heap bounds that do
# not exist in host-side unit-test builds).
target_compile_definitions(eas_kernel PRIVATE EAS_TARGET)
target_include_directories(eas_kernel PRIVATE
    ${CMAKE_CURRENT_SOURCE_DIR}
)

if(CONFIG_MALLOC_DEFAULT_HEAP)
    target_sources(eas_kernel PRIVATE mm.c)
endif()

if(CONFIG_WORKQUEUE)
    target_sources(eas_kernel PRIVATE work.c)
endif()
