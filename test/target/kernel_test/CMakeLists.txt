#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#
# Target-side kernel tests.
#
# The test suites are gathered under the single "test_kernel" shell
# command (test_kernel.c registers it).  The library is linked with
# --whole-archive (WHOLE_ARCHIVE below) because the shell command is
# registered via a linker section with no symbol reference pointing at
# these objects, so --gc-sections would otherwise drop them.
#
# TCP/IP stack tests live in ../test_net (test_net / test_udp /
# test_tcp shell commands).

eas_library(eas_test_target
    SOURCES
        test_kernel.c
        test_thread.c
        test_sem.c
        test_mm.c
        test_sched.c
        test_mutex.c
        test_event.c
        test_msgq.c
        test_work.c
        test_fp.c
        heap_diag.c
    CONFIG TEST
    DEPENDS eas_shell
    WHOLE_ARCHIVE
)
if(CONFIG_TEST)
    target_include_directories(eas_test_target PRIVATE
        ${CMAKE_CURRENT_SOURCE_DIR}
        ${EAS_ROOT}/test/target
        ${EAS_ROOT}/kernel
    )
endif()

if(CONFIG_TEST AND CONFIG_ARCH_TRICORE)
    target_sources(eas_test_target PRIVATE test_tricore.c)
endif()
