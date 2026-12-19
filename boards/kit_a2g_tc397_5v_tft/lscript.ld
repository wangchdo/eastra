/* SPDX-License-Identifier: Apache-2.0 */
#include <generated/autoconf.h>
OUTPUT_FORMAT("elf32-tricore")
OUTPUT_ARCH("tricore")
ENTRY(_boot)
MEMORY
{
    FLASH (rx) : ORIGIN = 0xa0000000, LENGTH = 3M
    RAM (rwx) : ORIGIN = CONFIG_RAM_BASE, LENGTH = CONFIG_RAM_SIZE
}
/* Explicit segments prevent ld from including ELF headers at addresses
 * below PFlash (0x9ffffxxx), which an ELF loader could try to program. */
PHDRS
{
    flash PT_LOAD FLAGS(5);
    data PT_LOAD FLAGS(6);
    zero PT_LOAD FLAGS(6);
}
SECTIONS
{
    .text : ALIGN(8) {
        KEEP(*(.text.boot))
        *(.text .text.*)
    } > FLASH :flash
    .traptab_cpu0 : ALIGN(256) {
        __TRAPTAB_CPU0 = .;
        KEEP(*(.traptab_cpu0))
    } > FLASH :flash
    .inttab_cpu0 : ALIGN(8192) {
        __INTTAB_CPU0 = .;
        KEEP(*(.inttab_cpu0))
    } > FLASH :flash
    .rodata : ALIGN(8) {
        *(.rodata .rodata.* .srodata .srodata.*)
    } > FLASH :flash
    /* EAS_SYS_INIT entry table (include/eas/init.h): one region
     * per level, sorted by the decimal prio encoded in the section
     * name -- the three wildcard widths run 0-9, 10-99, 100-999 in
     * ascending numeric order (the Zephyr trick).  The entries are
     * const and never written, so the table stays in flash. */
    .eas_init : ALIGN(8) {
        __eas_init_start__ = .;
        __eas_init_EARLY_start__ = .;
        KEEP(*(SORT(.eas.init.EARLY.P_?)))
        KEEP(*(SORT(.eas.init.EARLY.P_??)))
        KEEP(*(SORT(.eas.init.EARLY.P_???)))
        __eas_init_PRE_SCHED_start__ = .;
        KEEP(*(SORT(.eas.init.PRE_SCHED.P_?)))
        KEEP(*(SORT(.eas.init.PRE_SCHED.P_??)))
        KEEP(*(SORT(.eas.init.PRE_SCHED.P_???)))
        __eas_init_SYSTEM_start__ = .;
        KEEP(*(SORT(.eas.init.SYSTEM.P_?)))
        KEEP(*(SORT(.eas.init.SYSTEM.P_??)))
        KEEP(*(SORT(.eas.init.SYSTEM.P_???)))
        __eas_init_APP_start__ = .;
        KEEP(*(SORT(.eas.init.APP.P_?)))
        KEEP(*(SORT(.eas.init.APP.P_??)))
        KEEP(*(SORT(.eas.init.APP.P_???)))
        __eas_init_end__ = .;
    } > FLASH :flash

    /* Typo guard: any .eas.init.* input the table above did not
     * consume (an undefined level token in EAS_SYS_INIT) lands
     * here and fails the link instead of silently never running. */
    .eas_init_orphan : ALIGN(8) {
        KEEP(*(SORT(.eas.init.*)))
    } > FLASH :flash
    ASSERT(SIZEOF(.eas_init_orphan) == 0,
           "EAS_SYS_INIT: undefined init level")


    .data : ALIGN(8) {
        _sdata = .;
        __eas_shell_cmd_start__ = .;
        KEEP(*(SORT(.eas.shell.cmd.*)))
        __eas_shell_cmd_end__ = .;
        *(.data .data.* .sdata .sdata.*)
        . = ALIGN(8);
        _edata = .;
    } > RAM AT > FLASH :data
    _sidata = LOADADDR(.data);
    .bss (NOLOAD) : ALIGN(8) {
        __bss_start__ = .;
        *(.bss .bss.* .sbss .sbss.*)
        *(COMMON)
        . = ALIGN(8);
        __bss_end__ = .;
    } > RAM AT > RAM :zero
    .tricore_boot (NOLOAD) : ALIGN(64) {
        __tricore_csa_start = .;
        . += CONFIG_TRICORE_CSA_COUNT * 64;
        __tricore_csa_end = .;
        __tricore_boot_stack_start = .;
        . += CONFIG_ISR_STACK_SIZE;
        __tricore_boot_stack_end = .;
        . = ALIGN(8);
        __heap_start__ = .;
    } > RAM AT > RAM :zero
    __heap_end__ = ORIGIN(RAM) + LENGTH(RAM);
    ASSERT(__heap_end__ - __heap_start__ >= 16384, "TC397: less than 16 KiB kernel heap")
    ASSERT((__tricore_csa_start & 63) == 0, "CSA alignment")
    ASSERT((__tricore_csa_end & 0x0fc00000) == 0, "CSA address not PCXI encodable")
    ASSERT(SIZEOF(.traptab_cpu0) == 256, "trap table must have eight 32-byte entries")
    ASSERT(SIZEOF(.inttab_cpu0) == 8192, "IRQ table must have 256 32-byte entries")
    /DISCARD/ : { *(.note.GNU-stack) *(.callinfo) }
    .gnu.attributes 0 : { KEEP(*(.gnu.attributes)) }
}
