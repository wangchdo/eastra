# Boot Initialization (`EAS_SYS_INIT`) and Application `main()`

## `EAS_SYS_INIT`

`EAS_SYS_INIT(fn, level, prio)` (`include/eas/init.h`) registers a
non-driver init function into the boot sequence via a linker section.
`prio` is a decimal literal `0`-`999` with **no leading zeros** (it is
stringified into the section name for linker `SORT`).

Levels and fixed priority points:

- **`EARLY`**: runs in `eas_boot()`, right after `eas_board_init()` --
  no heap, no kernel objects.  Generated DT entries own the first two
  priorities:
  - `0`: `dt_init_early` (early DT instances: interrupt controllers
    first, console UART included)
  - `1`: `dt_console_init` (console selection + boot banner from the DT
    model)
  - `2+`: `printk` works from here on; boards bring up neither the
    interrupt controller nor the console themselves.
- **`PRE_SCHED`**: runs after `eas_kernel_init()`, scheduler not yet
  running.
- **`SYSTEM`**: runs on the main thread once the console and scheduler
  are up:
  - `0-9` core services: logging drain thread (`5`)
  - `10-19` interactive: shell (`10`)
  - `30-69` net chain: net stack (`30`), board NIC facts (`40`, e.g.
    STM32 PHY release), `dt_init_late` (`50`, bridge emitted by
    `scripts/dt/gen_dt.py`), deployment config (`60`)
  - `70+` modules
- **`APP`**: right before `main()`; module auto-starts (`N` entries
  coexist).

## Drivers and interrupt controllers

Drivers do **not** use `EAS_SYS_INIT`: DT instances keep the generated
`dt_init_early()` / `dt_init_late()` bring-up in phandle dependency
order.  Interrupt controllers are DT instances too (`drivers/intc/`:
GIC-400 and PLIC); only the Cortex-M NVIC, which needs no bring-up, has
no DT node.

## Application `main()` and `WHOLE_ARCHIVE`

`int main(void)` (`include/eas/app.h`) is the application entry: the
board's main thread calls it after the shell, networking, and `APP`
entries; returning does not exit the system.

- A linked app overrides the board's weak default `main()`.  The library
  carrying the strong definition **must** be linked `WHOLE_ARCHIVE`, or
  the weak default wins silently.
- Any library carrying `EAS_SYS_INIT` entries needs `WHOLE_ARCHIVE` too,
  because nothing else references the section entry objects.
