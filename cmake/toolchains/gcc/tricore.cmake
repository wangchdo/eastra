# SPDX-License-Identifier: Apache-2.0
set(CMAKE_SYSTEM_NAME Generic)
set(CMAKE_SYSTEM_PROCESSOR tricore)
set(CROSS_COMPILE tricore-elf- CACHE STRING "TriCore GCC prefix, optionally an absolute path")
set(_tc_exe "")
if(CMAKE_HOST_WIN32)
    set(_tc_exe ".exe")
endif()
set(CMAKE_C_COMPILER ${CROSS_COMPILE}gcc${_tc_exe})
set(CMAKE_ASM_COMPILER ${CROSS_COMPILE}gcc${_tc_exe})
set(CMAKE_AR ${CROSS_COMPILE}ar${_tc_exe})
set(CMAKE_RANLIB ${CROSS_COMPILE}ranlib${_tc_exe})
set(CMAKE_OBJCOPY ${CROSS_COMPILE}objcopy${_tc_exe})
set(CMAKE_OBJDUMP ${CROSS_COMPILE}objdump${_tc_exe})
set(CMAKE_NM ${CROSS_COMPILE}nm${_tc_exe})
set(CMAKE_TRY_COMPILE_TARGET_TYPE STATIC_LIBRARY)
set(CMAKE_LINK_LIBRARY_USING_WHOLE_ARCHIVE
    "LINKER:--whole-archive" "<LINK_ITEM>" "LINKER:--no-whole-archive")
set(CMAKE_LINK_LIBRARY_USING_WHOLE_ARCHIVE_SUPPORTED TRUE)
# Use GCC's default large data model. Explicit -msmall=0 / -mabs=0
# mean unlimited thresholds on TriCore, not disabled addressing models.
set(EAS_ARCH_CFLAGS -mcpu=${CONFIG_TRICORE_MCPU})
set(EAS_ARCH_LDFLAGS -mcpu=${CONFIG_TRICORE_MCPU})
