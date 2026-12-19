# TC397 CPU0 port

The Infineon KIT_A2G_TC397_5V_TFT runs eastra on CPU0 (TriCore TC1.6.2).
The port supports a polling ASCLIN0 console, the STM0 system tick and a
320 x 240 RGB565 LVGL dashboard. Secondary cores and touch input are outside
the scope of this port.

## Build

Use CMake, a build tool, Python with kconfiglib, PyYAML and Jinja2, the
device tree compiler and a tricore-elf GCC toolchain supporting
`-mcpu=tc39xx`. Run the following from the directory containing the
`eastra` checkout. Adjust the toolchain prefix to the local installation.

```sh
cmake -S eastra -B build/tc397_kernel \
  -DBOARD=kit_a2g_tc397_5v_tft \
  -DMODULES=boards/kit_a2g_tc397_5v_tft/test.conf \
  -DCROSS_COMPILE=/path/to/bin/tricore-elf-
cmake --build build/tc397_kernel
```

For the dashboard, provide LVGL 9.5 through the external
[manifest](external-content.md).

```sh
cmake -S eastra -B build/tc397_lvgl \
  -DBOARD=kit_a2g_tc397_5v_tft \
  -DMANIFEST="$PWD/manifest.yaml" \
  -DMODULES=samples/application/tc397_lvgl \
  -DCROSS_COMPILE=/path/to/bin/tricore-elf-
cmake --build build/tc397_lvgl
```

## Startup and board wiring

Program the loadable segments of `eastra.elf` at their physical PFlash
addresses. The entry point is `_boot` at `0xa0000000`. Reset boot requires
a valid boot mode header pointing to the application. The port leaves
the UCB and boot mode headers unchanged.

CPU0 uses 240 KiB of local DSRAM starting at `0xd0000000`. Startup runs
with `PSW = 0xB80` (`PSW.IS = 1`, interrupt-stack mode) so boot-time traps
and `arch_syscall_start()` do not reset `A10` over active boot frames; the
first thread `RFE` loads `PSW = 0x980`. Before the first `CALL`, `_boot`
installs `ISP`, `BTV` and `BIV` under CPU ENDINIT protection and
initializes the hardware context save area (CSA) free list (`FCX`/`LCX`).
`tc_boot()` disables the CPU0 and safety watchdogs before C runtime
initialization. The board then disables the TLF35584 window watchdog over
QSPI2/SLSO1 (referenced through the `pmic` alias on `qspi2`) and checks the
active configuration. Other protected PMIC settings are preserved.

The 20 MHz crystal supplies the PLLs for the 300 MHz CPU and 100 MHz
STM, SPB and ASCLIN fast clocks. On warm entry the port checks the PLL
and divider settings before reusing them.

- ASCLIN0 uses P14.0 for TX and P14.1 for RX at 115200 8N1.
- TLF35584 uses QSPI2 on P15.8 (SCLK), P15.6 (MOSI), P15.7 (MISO) and
  P14.2 (SLSO1).
- The ILI9341 serial bridge uses CS P20.6, SCLK P20.13, MOSI P20.14 and
  backlight P15.0. It accepts 10-bit commands and 16-bit data, followed
  by a dummy word and a clock pulse after chip select goes high.
- The dashboard updates uptime, CPU load and a progress bar. An independent
  thread toggles D107 on P13.0 every 500 ms.

## Context management

Each thread stores a lower-context PCXI link in `sp`. The default pool
(`CONFIG_TRICORE_CSA_COUNT`) contains 512 aligned 64-byte CSAs with eight
records reserved for trap handling (`LCX`). Each new thread needs a lower
and an upper record; on CSA exhaustion `arch_stack_init()` leaves `sp`
NULL so `eas_thread_create()` cleans up and returns NULL. With
`CONFIG_ARCH_THREAD_CLEANUP` selected by `ARCH_TRICORE`, the kernel
reclaims the saved CSA chain via `arch_thread_cleanup()` inside the
critical section on deletion, idle reaping or reuse of a dormant static
thread control block. Delete a parked worker with `eas_thread_delete()`
before reusing its storage.

SYSCALL and STM interrupts share the context-switch path. Hardware trap
and interrupt entry masks interrupts (`ICR.IE = 0`), and handlers keep
them masked until return; kernel critical sections use atomic `disable` /
`restore`. Each connected IRQ requires a distinct CPU priority. Hardware
IRQ numbers equal the SRC register byte offset divided by four. STM0 SR0
uses IRQ 192.

On the kernel image, run `test_tricore` to exercise thread reuse, dormant
deletion and interrupt preemption with D4/D8 preservation. Run `test_kernel`
repeatedly without resetting. Each run should report matching free CSA
counts before and after the suite. For a halted CPU, inspect
`tc_last_trap_class` and `tc_last_trap_tin` in the debugger.
