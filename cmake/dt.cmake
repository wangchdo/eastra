#
# Copyright (c) 2026 Chengdong Wang <wangcd91@gmail.com>
#
# Device-tree configuration generation.
#
# Compiles boards/<board>/board.dts with dtc and runs gen_dt.py to
# produce, in the build tree:
#
#   board.dtb                       compiled device tree
#   dt/<output>.c                   one generated config file per
#                                   driver template (drivers/**/*.dt.jinja2)
#   dt/include/dt_devices.h         externs + node/alias/chosen
#                                   instance macros + DT_INIT_* macros
#
# The generated sources are collected into the eas_dt static library
# (registered for kernel linking only when it has at least one source,
# i.e. when some driver ships a template).  Boards without board.dts
# skip DT generation entirely.
#
# Driver-side inputs are tracked so edits re-trigger generation:
#   - boards/<board>/board.dts (and any dts it includes, via gcc -E)
#   - drivers/**/*.dt.jinja2 templates
#   - scripts/dt/gen_dt.py itself
#

find_program(EAS_DTC_PROGRAM dtc)

set(EAS_DT_SCRIPT ${EAS_ROOT}/scripts/dt/gen_dt.py)
set(EAS_BOARD_DTS ${EAS_BOARD_DIR}/board.dts)
set(EAS_DT_DIR ${CMAKE_BINARY_DIR}/dt)
# The public header (dt_devices.h) goes to the shared generated
# include dir alongside autoconf.h, so it rides the existing
# build/<board>/include search path (see flags.cmake) instead of a
# DT-private one.  Only the .c instances stay in dt/.
set(EAS_DT_INCLUDE_DIR ${EAS_GENERATED_DIR})
set(EAS_DT_DTB ${CMAKE_BINARY_DIR}/board.dtb)

# Boards' DT description is compiled and rendered through
# self-declaring templates (*.dt.jinja2) under drivers/ and subsys/;
# the in-template {% set %} declarations carry compatible / output /
# prefix / declares (see gen_dt.py).
file(GLOB_RECURSE EAS_DT_TEMPLATES
     ${EAS_ROOT}/drivers/*/*.dt.jinja2
     ${EAS_ROOT}/subsys/*/*.dt.jinja2)
set(EAS_DT_TEMPLATE_ROOTS ${EAS_ROOT}/drivers ${EAS_ROOT}/subsys)

set(EAS_DT_GENERATED_SOURCES "")  # filled below when generation runs

if(EAS_DTC_PROGRAM AND EXISTS ${EAS_BOARD_DTS} AND EAS_DT_TEMPLATES)

    # dtc does not follow /include/ or include guards; preprocess with
    # gcc -E so .dtsi files and #defines work.  -MT/-MD gives us the
    # dependency file for incremental rebuilds.
    set(EAS_DT_DTS_PP ${CMAKE_BINARY_DIR}/board.dts.pp)
    set(EAS_DT_DEPFILE ${CMAKE_BINARY_DIR}/board.dts.d)

    # The list of outputs is only known after gen_dt.py runs (it comes
    # from the driver templates): gen_dt.py writes eas_dt_files.cmake
    # listing them, and that list is read back here at configure time
    # (the first-configure bootstrap below guarantees it exists).
    #
    # The generated sources (and dt_devices.h) must be declared as
    # real OUTPUTs of the command BEFORE it is defined.  Without
    # that, ninja plans the whole build before gen_dt.py rewrites
    # them and links the stale eas_dt archive in the same pass (the
    # recompile only happens on the NEXT build).
    set(EAS_DT_STAMP ${CMAKE_BINARY_DIR}/eas_dt.stamp)
    set(EAS_DT_FILES_CMAKE ${CMAKE_BINARY_DIR}/eas_dt_files.cmake)
    set(EAS_DT_HEADER ${EAS_DT_INCLUDE_DIR}/dt_devices.h)

    # First-configure bootstrap (mirroring kconfig.cmake's first-run
    # execute_process): run the pipeline once so eas_dt_files.cmake
    # exists before the outputs are referenced below.
    if(NOT EXISTS ${EAS_DT_FILES_CMAKE})
        execute_process(
            COMMAND ${CMAKE_C_COMPILER} -E -P -x assembler-with-cpp
                    -I ${EAS_BOARD_DIR} -I ${EAS_ROOT}/boards -I ${EAS_ROOT}/soc
                    -o ${EAS_DT_DTS_PP} ${EAS_BOARD_DTS}
            RESULT_VARIABLE _dt_pp_rc
        )
        if(_dt_pp_rc EQUAL 0)
            execute_process(
                COMMAND ${EAS_DTC_PROGRAM} -I dts -O dtb -@
                        -o ${EAS_DT_DTB} ${EAS_DT_DTS_PP}
                RESULT_VARIABLE _dt_dtc_rc
            )
        endif()
        if(_dt_pp_rc EQUAL 0 AND _dt_dtc_rc EQUAL 0)
            execute_process(
                COMMAND ${Python3_EXECUTABLE} ${EAS_DT_SCRIPT}
                        ${EAS_DT_DTB} ${EAS_DT_DIR} ${EAS_DT_INCLUDE_DIR}
                        ${EAS_BOARD_DTS} ${EAS_DT_FILES_CMAKE}
                        ${EAS_DT_TEMPLATE_ROOTS}
                RESULT_VARIABLE _dt_gen_rc
            )
        endif()
        if(NOT (_dt_pp_rc EQUAL 0 AND _dt_dtc_rc EQUAL 0 AND _dt_gen_rc EQUAL 0))
            message(FATAL_ERROR "device-tree generation failed")
        endif()
    endif()
    include(${EAS_DT_FILES_CMAKE})

    add_custom_command(
        OUTPUT ${EAS_DT_STAMP} ${EAS_DT_GENERATED_SOURCES} ${EAS_DT_HEADER}
        COMMAND ${CMAKE_C_COMPILER} -E -P -x assembler-with-cpp
                -I ${EAS_BOARD_DIR} -I ${EAS_ROOT}/boards -I ${EAS_ROOT}/soc
                -MD -MT ${EAS_DT_STAMP} -MF ${EAS_DT_DEPFILE}
                -o ${EAS_DT_DTS_PP} ${EAS_BOARD_DTS}
        COMMAND ${EAS_DTC_PROGRAM} -I dts -O dtb -@
                -o ${EAS_DT_DTB} ${EAS_DT_DTS_PP}
        COMMAND ${Python3_EXECUTABLE} ${EAS_DT_SCRIPT}
                ${EAS_DT_DTB} ${EAS_DT_DIR} ${EAS_DT_INCLUDE_DIR}
                ${EAS_BOARD_DTS} ${EAS_DT_FILES_CMAKE}
                ${EAS_DT_TEMPLATE_ROOTS}
        COMMAND ${CMAKE_COMMAND} -E touch ${EAS_DT_STAMP}
        DEPENDS ${EAS_BOARD_DTS} ${EAS_DT_TEMPLATES} ${EAS_DT_SCRIPT}
        COMMENT "DT: generating driver configuration from board.dts"
    )
    add_custom_target(eas_dt_stamp
        DEPENDS ${EAS_DT_STAMP} ${EAS_DT_GENERATED_SOURCES} ${EAS_DT_HEADER})

    # dt_init.c carries the EAS_SYS_INIT registrations gen_dt.py
    # emits (the early DT phase and the console selection as
    # EARLY-level entries, the late DT phase as a SYSTEM-level one):
    # nothing references those entries, so that object must be
    # force-linked.
    # Keep it OUT of eas_dt (whose members are pulled per reference)
    # and give it its own WHOLE_ARCHIVE library -- the eas_library
    # house rule for section-registered content.
    list(REMOVE_ITEM EAS_DT_GENERATED_SOURCES ${EAS_DT_DIR}/dt_init.c)

    add_library(eas_dt STATIC ${EAS_DT_GENERATED_SOURCES})
    target_link_libraries(eas_dt PUBLIC eas_include_flags eas_compile_flags)
    # Each generated file includes driver-private headers (e.g.
    # uart_16550_prv.h) -- but only from its own declaring driver's
    # directory.  Scope the include path per source file (not the
    # whole target) so one driver's private headers are never
    # reachable from another driver's generated code.
    foreach(entry ${EAS_DT_FILE_DECL_DIRS})
        string(REGEX REPLACE "\\|.*$" "" _src "${entry}")
        string(REGEX REPLACE "^[^\\|]*\\|" "" _dir "${entry}")
        set_source_files_properties(${_src} PROPERTIES
            INCLUDE_DIRECTORIES "${_dir}"
        )
    endforeach()
    add_dependencies(eas_dt eas_kconfig eas_dt_stamp)
    set_property(GLOBAL APPEND PROPERTY EAS_KERNEL_LIBS eas_dt)

    add_library(eas_dt_init STATIC ${EAS_DT_DIR}/dt_init.c)
    target_link_libraries(eas_dt_init PUBLIC eas_include_flags eas_compile_flags)
    add_dependencies(eas_dt_init eas_kconfig eas_dt_stamp)
    set_property(GLOBAL APPEND PROPERTY EAS_KERNEL_LIBS
        "$<LINK_LIBRARY:WHOLE_ARCHIVE,eas_dt_init>")

    # dt_devices.h lives in the shared generated include dir that
    # eas_include_flags already exports; make sure it exists before
    # anything that consumes that dir compiles (same pattern as the
    # eas_kconfig dependency in flags.cmake).
    add_dependencies(eas_include_flags eas_dt_stamp)

else()
    if(EXISTS ${EAS_BOARD_DTS} AND NOT EAS_DTC_PROGRAM)
        message(WARNING "board.dts found but dtc is not installed; "
                        "DT generation skipped")
    endif()
endif()
