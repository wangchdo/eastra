# Architecture, Module Boundaries, and Dependency Rules

This document is the architectural contract of `eastra`.  It maps the
actual layers, components, dependency directions, and boundaries so both
humans and coding agents preserve modularity and prevent architectural
drift.  Rules marked **[enforced]** are verified mechanically by
`python scripts/check_repo.py`.

---

## 1. System Layers

```
  +-------------------------------------------------------------------+
  |  samples/ (application/, commands/)  &  external apps (manifest)  |
  +---------------------------------+---------------------------------+
                                    |
                                    v
  +---------------------------------+---------------------------------+
  |  boards/  (board.dts, defconfig, system.c, main.c)                |
  |  soc/     (declarative only: <soc>.dtsi, Kconfig, Kconfig.defcfg) |
  +---------------------------------+---------------------------------+
                                    |
                                    v
  +---------------------------------+---------------------------------+
  |  subsys/  (console, shell, log, net, sd, fs, ipc, bt, audio, ui)  |
  +---------------------------------+---------------------------------+
                                    |
                                    v
  +---------------------------------+---------------------------------+
  |  drivers/ (struct device + DT templates; drivers/intc/ for GIC/PLIC)
  +---------------------------------+---------------------------------+
                                    |
                                    v
  +-----------------------+         |         +-----------------------+
  |  kernel/              |<-- <eas/arch.h> ->|  arch/                |
  |  sched, IPC, timers,  |                   |  arm, arm64, riscv    |
  |  workq, mm, irq       |                   |  (traps, ctx, mmu, fp)|
  +-----------+-----------+                   +-----------+-----------+
              |                                           |
              +---------------------+---------------------+
                                    v
  +-------------------------------------------------------------------+
  |  lib/     (heap/TLSF, utils/printk+ringbuf, libc/{eas,common})    |
  +-------------------------------------------------------------------+
```

**Public contract**: `include/eas/` is the **sole cross-layer header
interface** (top-level kernel/core headers plus `audio/`, `drivers/`,
`ipc/`, `net/`, `sd/`, `sys/`).  Headers stored beside `.c` files are
layer-private.

---

## 2. Build & Composition Pipeline

Two entry modes share one pipeline (see `docs/external-content.md` and
`docs/configuration.md`):

1. **Pre-project (`cmake/bootstrap.cmake`)**:
   - Resolves `BOARD` (`boards/<board>/board.cmake` -> `SOC` + `ARCH`).
   - Loads external manifest if configured (`cmake/external.cmake` +
     `scripts/external/parse_manifest.py`).
   - Merges Kconfig (`boards/<board>/defconfig` + `soc/<soc>/Kconfig.defconfig`
     + `MODULES` `prj.conf`/fragments) via `scripts/kconfig/run_kconfig.py`
     into `autoconf.h` and `kconfig.cmake`.
2. **Post-project (`cmake/platform.cmake`)**:
   - Compiles `boards/<board>/board.dts` (+ `soc/<soc>/<soc>.dtsi`)
     through `scripts/dt/gen_dt.py` and per-driver Jinja2 templates into
     `generated/dt_devices.h` and `dt_init.c` (`dt_init_early()`,
     `dt_console_init()`, `dt_init_late()` in phandle dependency order).
   - Registers each enabled module via `eas_library(... CONFIG ... DEPENDS ...)`.
     Libraries carrying `EAS_SYS_INIT` hooks or a strong `main()` override
     must pass `WHOLE_ARCHIVE` (see `docs/boot-init.md`).

---

## 3. Module & Component Dependency Map

### 3.1 Core (`lib/`, `arch/`, `kernel/`)

- **`lib/`** (`eas_heap`, `eas_utils`, `eas_libc`, `eas_libc_common`):
  - Freestanding TLSF allocator, `ringbuf`, `printk`, and libc/newlib
    syscall shims.
  - Only touches `eas/console.h` (`printk.c`, `syscalls.c`), `eas/log.h`
    (`heap.c`), and `eas/arch.h` / `eas/compiler.h`.
  - **Must not** depend on `drivers/`, `kernel/` internals, `subsys/net`,
    `subsys/shell`, `boards/`, or `samples/`.
- **`kernel/`** (`eas_kernel`):
  - Scheduler (`sched.c`), threads (`thread.c`), IPC (`mutex.c`, `sem.c`,
    `event.c`, `msgq.c`), timers/clock (`timer.c`, `clock.c`), workqueues
    (`work.c`), IRQ dispatch (`irq.c`), heap wrapper (`mm.c`), boot init
    (`init.c`).
  - Hardware-agnostic: talks to CPU ports exclusively via `<eas/arch.h>`.
  - Kernel-private headers (`kernel/sched.h`, `kernel/mutex.h`) stay
    internal to `kernel/` (with narrow test/trap exceptions below).
- **`arch/`** (`arch/arm`, `arch/arm64`, `arch/riscv` -> `eas_arch`):
  - Implements `<eas/arch.h>` (context switch, IRQ lock/restore, tick
    timer, exception vectors, stack guard, optional MMU and FP/SIMD).
  - Calls into `kernel/` only through `<eas/irq.h>`, `<eas/fatal.h>`,
    `<eas/thread.h>`, and `arch/*/trap.c -> kernel/sched.h`.
  - Calls interrupt controller drivers exclusively via
    `eas/drivers/gic_v2.h` (`arm64`) and `eas/drivers/plic_sifive.h`
    (`riscv`).  Cortex-M NVIC needs no DT driver.

### 3.2 Drivers (`drivers/`)

Every driver implements a `struct device` class under `include/eas/drivers/`
and is instantiated from devicetree (never `EAS_SYS_INIT`).

- **Interrupt controllers (`drivers/intc/`)**: `gic_v2`, `plic_sifive`.
  Initialized first in `dt_init_early()`.
- **Bus & core peripheral drivers**: `serial`, `gpio`, `pinctrl`, `i2c`,
  `spi`, `dma`, `i2s`, `timer`, `adc`, `dac`, `sram`, `display`,
  `mailbox`.  Depend only on `eas/device.h`, `eas/drivers/*`, and core
  kernel primitives (`irq.h`, `thread.h`, `log.h`).
- **Bus-client device drivers**: `codec` (`es8388`), `imu` (`qma6100p`),
  `magnetometer` (`st480mc`), `dht11`.  Consume bus providers (`i2c`,
  `gpio`) through `struct device` phandles from DT.
- **Subsystem-backend drivers** (the **only** drivers allowed to import
  subsystem headers):
  - `drivers/ethernet` (`e1000`, `eth_stm32`) -> `subsys/net` (`eas/net/*`)
  - `drivers/input` (`gpio_keys`, `gt9xxx`) -> `subsys/input` (`eas/input.h`)
  - `drivers/sd` (`sdio_stm32`, `sd_spi`) -> `subsys/sd` (`eas/sd/*`)

### 3.3 Subsystems (`subsys/`)

All inter-subsystem dependencies form a strict acyclic DAG:

```
  Interactive / Logging:
    drivers/serial  <--  subsys/console  <--  subsys/shell
                              ^                     ^
                              |                     | (optional log cmd)
                          subsys/log  --------------+

  Networking (subsys/net):
    drivers/ethernet  -->  net (L2/L3/L4 + nbuf/memp)  -->  subsys/shell (opt)
                             ^
                             |
                         net_socket (BSD sockets)
                          ^      ^      ^      ^
                          |      |      |      |
                        dhcp    dns   sntp    http (also -> dns)

  Storage:
    drivers/sd  -->  subsys/sd (eas_sd_card)  <--  subsys/fs/fatfs (+ ext fatfs)

  Wireless / IPC:
    drivers/mailbox  <--  subsys/ipc (rpmsg)  <--  subsys/bluetooth (+ ext nimble)

  Audio / UI:
    drivers/{i2s,codec}  <--  subsys/audio (eas_audio_card)
    drivers/input        -->  subsys/input (event bus)
    drivers/display + subsys/input [+ subsys/fs/fatfs]  <--  subsys/lvgl (+ ext lvgl)
```

### 3.4 SoC, Boards, Samples, and External Content

- **`soc/`**: **declarative only** (`.dtsi`, `Kconfig`, `Kconfig.defconfig`;
  zero C/ASM files).  Holds SoC-wide MMIO addresses, IRQ lines, and
  shared peripheral nodes (`bcm2711`, `nrf5340`, `qemu_virt_arm64`,
  `qemu_virt_riscv`, `stm32f4xx`, `stm32l4x5`).
- **`boards/`**: uniform thin shell (`boards/<board>/include/board.h`,
  `system.c`, `main.c`, `board.dts`, `defconfig`, `board.cmake`,
  `CMakeLists.txt`).
  Carries clock/pin/MMU bring-up, board-wired DT enables, hardware-only
  `defconfig`, and weak default `main()`.  Must not contain reusable
  drivers or application logic, and must not manually bring up interrupt
  controllers or the console UART.
- **`samples/`**:
  - `samples/application/`: overrides weak `main()` (at most one per image).
  - `samples/commands/`: registers shell commands only; composable in sets.
- **External content**: third-party libraries (FatFS, NimBLE, LVGL) and
  product apps live outside this repository via `manifest.yaml` (see
  `docs/external-content.md`).  Never vendor third-party trees into
  `eastra`.

---

## 4. Forbidden Edges & Anti-Drift Rules

1. **`kernel/` stays pure [enforced]**: no includes of `eas/drivers/`,
   `eas/device.h`, `eas/net/`, `eas/audio/`, `eas/bluetooth.h`,
   `eas/shell.h`, `eas/console.h`, `eas/log.h`, `eas/sd/`, `eas/ipc/`,
   `eas/input.h`, or `eas/app.h`.
2. **No floating point in `kernel/` [enforced]**: `float`/`double` are
   forbidden in `kernel/*.[ch]`; FP/SIMD belongs in `arch/` behind
   Kconfig.
3. **`lib/` stays foundational [enforced]**: no includes of `eas/drivers/`,
   `eas/device.h`, `eas/net/`, `eas/audio/`, `eas/bluetooth.h`,
   `eas/shell.h`, `eas/sd/`, `eas/ipc/`, `eas/input.h`, `eas/app.h`, or
   kernel-private headers.
4. **Kernel-private headers do not leak [enforced]**:
   - `kernel/sched.h`: allowed only in `kernel/`, `test/`, and `arch/*/trap.c`.
   - `kernel/mutex.h`: allowed only in `kernel/` and `test/host/`.
5. **`arch/` stays peripheral-agnostic [enforced]**: from `eas/drivers/`,
   `arch/` may include only `eas/drivers/gic_v2.h` and
   `eas/drivers/plic_sifive.h`.
6. **Drivers initialize via DT, never `EAS_SYS_INIT` [enforced]**:
   `EAS_SYS_INIT` is forbidden anywhere under `drivers/`.
7. **Drivers stay below subsystems [enforced]**: outside the three
   designated backend classes (`drivers/ethernet -> eas/net/*`,
   `drivers/input -> eas/input.h`, `drivers/sd -> eas/sd/*`), drivers
   must not include subsystem headers (`eas/net/*`, `eas/input.h`,
   `eas/sd/*`, `eas/shell.h`, `eas/console.h`, `eas/audio/*`,
   `eas/ipc/*`, `eas/bluetooth.h`).
8. **`soc/` stays declarative [enforced]**: no `.c`, `.h`, or `.S` source
   files under `soc/`.
9. **No cross-directory `../` includes [enforced]**: use `<eas/...>`
   public headers.  (Single legacy allowlisted exception in
   `scripts/check_repo.py`: `subsys/lvgl/font_file.c -> ../fs/fatfs/ffconf.h`.)

---

## 5. Mechanical Enforcement

| Check | Command |
|---|---|
| All **[enforced]** rules above + doc path freshness + LF endings | `python scripts/check_repo.py` |
| C/C++ formatting, SPDX headers, CMake style | `python scripts/check_style.py --diff` |
| Full verification (style + repo + host CTest + 5 QEMU targets) | `python scripts/verify.py --all --build` |
| Commit subject format & `Signed-off-by` | `.githooks/commit-msg` (opt-in) |
