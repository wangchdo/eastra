# Agent Workflow Notes

## External content root

(The full guide, including the manifest.yaml format and the
framework-side pieces, lives in docs/external-content.md.)

The repository is a pure platform tree: application code and
third-party sources live OUTSIDE it, in a user-chosen directory
(anywhere but inside this checkout), described by a manifest.yaml.
The manifest is the single source of truth for the assembly's DATA
-- platform checkout location (`platform: path:`) and third-party
repositories (`projects:`, with url/rev pins and paths relative to
the manifest).  What to BUILD on top is an invocation concern, not
a manifest concern: modules are selected with -DMODULES or by the
app entry.  Knowing where the manifest is, is knowing the layout.

    <external root>/           e.g. the checkout's parent
        manifest.yaml          the assembly manifest (data + pins)
        apps/                  product applications
            ble_demo/          demo app (its own build entry)
        third_party/           third-party checkouts, pinned per the
            fatfs/              manifest's url/rev
            mynewt-nimble/
        eastra/             the platform checkout (the build entry)

Product apps (directories with CMakeLists.txt + prj.conf + optional
Kconfig) are built as their own entry, Zephyr-sample style.  The
assembly is carried by EAS_BASE / MANIFEST: environment
variables set once per shell, or -D flags per configure (which
win).  The app's CMakeLists stays as simple as any in-tree sample
-- find_package(Eas REQUIRED HINTS ${EAS_BASE} $ENV{EAS_BASE}),
its literal project(), its own eas_library() calls.
eas-config.cmake runs the pre-project pipeline in the app's scope,
the project() loads the cross toolchain, and the post-project body
rides along through CMAKE_PROJECT_INCLUDE:

    cmake -S <ext-root>/apps/<app> -B <ext-root>/build/<app> \
          -DBOARD=<board> -GNinja
    cmake --build <ext-root>/build/<app>

Alternatively the platform checkout itself can be configured with
-DMANIFEST=<file> (build.py: `--ext <manifest.yaml or
dir>`): its directory is the external content root, its platform
path is validated against the running checkout, and its projects
become the EAS_EXT_* source locations; a project may set
`is_eas_module: true` to also join the MODULES resolution (prj.conf
merged, own Kconfig sourced, eas_library() calls register into the
image).

`scripts/external/parse_manifest.py` renders the manifest into
`EAS_EXT_*` variables at configure time (via `cmake/external.cmake`,
which validates everything and fails early with hints); the build
never fetches anything itself.  `scripts/external/repos.py` manages
the checkouts against the pins (`status` / `fetch [--force]` /
`--only NAME`).  There is deliberately NO module/discovery
mechanism: directories not named in the manifest do not exist to
the build.  Configs that compile third-party sources
(CONFIG_FS_FATFS, CONFIG_BLUETOOTH) require the root, everything
else ignores it.

## Configuration (defconfig + MODULES)

Board defconfigs under `boards/<board>/defconfig` carry hardware
facts only (RAM, IRQ lines, which drivers the board wires up).
What ships on top -- samples, business features -- is app config:

    cmake -B build/stm32f407zg-explorer -DBOARD=stm32f407zg-explorer \
        -DMODULES="samples/commands/audio;samples/commands/button"

Each MODULES entry is a directory (its prj.conf merges over the seed)
or a .config fragment file; later entries win.  Samples live in
`samples/<group>/<name>/` (Kconfig + CMakeLists.txt + a self-enabling
prj.conf) and are picked up automatically: the directory name maps
to the gating symbol `CONFIG_SAMPLE_<NAME>`.  Fragments re-apply on
every regeneration and pin their symbols over menuconfig edits --
change the fragment, not the .config.

Sample groups (`samples/application/` vs `samples/commands/`):
- `application/` samples override the board's weak `main()`
  (eas/app.h) and self-start at boot -- **at most one** may be
  linked per image (a second fails the link with a duplicate
  main); dual-mode (own build entry or a MODULES entry), but
  always selected one at a time, never group-expanded.
- `commands/` samples are command-driven demos, modules only
  (their CMakeLists is a bare eas_library() registration) --
  `-DMODULES=samples/commands` takes the whole group, and a
  single one rides along from an application entry the same way.

Third-party-dependent samples (bleprph, fs) need
`-DMANIFEST` when built as standalone entries.  build.py
wraps both entries: `--app <name>` configures
samples/application/<name> as the build entry (build tree
build/<name>), without it the platform checkout itself is the
entry.

## Boot init (EAS_SYS_INIT) and the application main()

`EAS_SYS_INIT(fn, level, prio)` (include/eas/init.h) registers a
non-driver init into the boot sequence via a linker section; prio
is a decimal literal 0-999 (no leading zeros -- it is stringified
into the section name for SORT).  Levels and their fixed points:

- EARLY: eas_boot(), right after eas_board_init() -- no heap, no
  kernel objects.  The generated entries own the first two
  priorities: dt_init_early (0: the early DT instances, interrupt
  controllers first, the console UART included) and dt_console_init
  (1: console selection + the boot banner from the DT model), so
  printk works from prio 2 on and boards bring up neither the
  controller nor the console themselves.
- PRE_SCHED: after eas_kernel_init(), scheduler not running.
- SYSTEM: main thread once the console and scheduler are up; the
  logging drain thread (5) and the shell (10) self-register here,
  then the net chain -- net stack (30), board NIC facts (40, e.g.
  the STM32 PHY release), dt_init_late (50, bridge emitted by
  gen_dt.py), deployment config (60).  Bands: 0-9 core services,
  10-19 interactive, 30-69 net chain, 70+ modules.
- APP: right before main(); module auto-starts; N entries coexist.

Drivers do NOT use EAS_SYS_INIT: DT instances keep the generated
dt_init_early()/dt_init_late() bring-up (phandle dependency order).
Interrupt controllers are DT instances too (drivers/intc: the GIC-400
and the PLIC); only the Cortex-M NVIC, which needs no bring-up, has
no node.

`int main(void)` (include/eas/app.h) is THE application entry: the
board's main thread calls it after the shell, networking and APP
entries; returning does not exit the system.  A linked app overrides
the board's weak default -- the library carrying the strong
definition MUST be WHOLE_ARCHIVE, or the weak default wins
silently.  Any library carrying EAS_SYS_INIT entries needs
WHOLE_ARCHIVE too (nothing references the entry objects).

## Commit policy

- **Never commit automatically.** After finishing a change, stop and report;
  wait for the user's explicit confirmation, then commit.
- Commit messages follow the repo style: `<subsystem>: <summary>`
  (e.g. `kernel: ...`, `net/tcp: ...`), with a body explaining the change.
- Always include the sign-off trailer, i.e. use `git commit -s`:
  `Signed-off-by: Chengdong Wang <wangcd91@gmail.com>`

## Build verification

- Style check (run before committing C/C++/CMake changes):
  - While iterating, check only the uncommitted work (fast):
    `python scripts/check_style.py --diff`
    (`--fix-c --diff` reformats those C/C++ files in place;
    `--diff <rev>` / `--diff A..B` check a commit or range).
  - `python scripts/check_style.py` (whole tree) must report all
    files clean before a release or a push.
  - C/C++ file header: `/*`, ` * Copyright (c) <year> <owner>`,
    ` * SPDX-License-Identifier: Apache-2.0`, ` */` -- one space
    before every ` *`, as clang-format keeps it.  The older two-space
    spelling (`  * SPDX-...`) is what the checker rejects; do not
    copy it from an old file.
- Target builds and host unit tests: **do not run them yourself.**  After
  committing, remind the user to run:
  - `cmake -B build/qemu_riscv64 -DBOARD=qemu/riscv64 && cmake --build build/qemu_riscv64`
  - `cmake -B build/qemu_riscv32 -DBOARD=qemu/riscv32 && cmake --build build/qemu_riscv32`
  - `cmake -B build_host -S test/host && cmake --build build_host`
    (note: several test files have pre-existing -Werror unused-variable failures;
    only regressions in files actually touched matter).

## stm32f407zg-explorer on-hardware debug loop

Board ↔ PC wiring (ALIENTEK Explorer V3, STM32F407-compatible part):

- ST-Link (USB): SWD flash/debug via OpenOCD.
- USB-serial (onboard CH340): console/shell on **COM8, 115200 8N1**.
- Ethernet: direct cable to the lab Raspberry Pi (Pi 192.168.10.1
  on its wired NIC; the board acquires its address over DHCP from
  the Pi's dnsmasq at boot -- static fallback 192.168.10.10 when no
  server answers; net stack demos, `ping`/`tcp` tests; the Pi also
  rides Wi-Fi as `pi.local`, `ssh pi`).  The
  Pi-side peers live in `~/code/eastra-netpeer/` on it
  (`python3 test_net_helper.py --board-ip 192.168.10.10 \
  --bind-ip 192.168.10.1` backs `test_tcp`/`test_socket`), and its
  chronyd serves udp/123 for SNTP (`allow 192.168.10.0/24` in
  /etc/chrony/chrony.conf) -- nothing to run by hand for a time
  peer.

Flash + boot (build first with `python build.py --build
stm32f407zg-explorer`, then from `build/stm32f407zg-explorer/`):

    openocd -f interface/stlink.cfg -f target/stm32f4x.cfg \
        -c "program eastra.elf verify" \
        -c "reset halt" \
        -c "resume [expr [mrw 0x08000004] & ~1]" \
        -c "shutdown"

Gotchas learned on this board:

- **Warm resets can leave the ETH DMA dead until power cycle**:
  `reset halt`+`resume` (the flash recipe) sometimes boots with the
  ETH DMA register window unresponsive -- every TX descriptor
  stays OWN, `netstress tx` reports "N/20 sent, 20-N failed" and
  DHCP times out, while a byte-identical image works fine after a
  power cycle.  After ANY reflash, power-cycle the board before
  judging network behavior (clone-silicon reset-domain quirk, same
  family as the bootloader-vector one below).
- **The ETH DMA cannot fetch frame data from the FSMC SRAM
  window**: placing the TX/RX frame buffers in `.ext_ram` (even
  with descriptor rings kept internal) wedges the DMA engine --
  nothing leaves the wire, cold boot or not.  The DMA buffers stay
  in internal RAM; the CPU-only nbuf/memp pools are the network
  memory that may live in `.ext_ram`
  (CONFIG_NET_MEMP_POOLS_IN_EXT_RAM).
- **`reset run` bricks the boot**: the part vectors into the system
  bootloader on every warm reset regardless of BOOT0.  Always `reset
  halt` then `resume` at the flash reset vector (read live from
  0x08000004, Thumb bit masked) -- see board CMakeLists `flash` target.
- OpenOCD config files resolve relative to the CWD: run it from the
  build directory (or pass absolute paths).  Its banner and `mdw`
  output go to **stderr** -- scripts must read stderr.
- A reset-only OpenOCD session needs `-c init` before `reset halt`:
  `program` in the flash recipe inits implicitly, but a bare
  `reset halt` fails with "invalid command name reset".
- `build.py --app lvgl_studio` plus the whole `samples/commands`
  group overflows RAM by ~4 KB; ride single commands instead
  (`--module samples/commands/ping`).
- Live register peeks work while the target runs (`-c init -c "mdw
  <addr>"` without halting): useful for IDR pin sampling and
  verifying what the driver actually wrote.  Each OpenOCD session
  costs ~0.5 s; per-sample wall-clock timing is coarse.
- `gpio get <pin>` re-muxes the pin as GPIO input and breaks any
  peripheral AF using it (PWM, capture) until the next reboot.

Serial shell interaction (pyserial, `pip install pyserial` present):

- The shell prints `$ ` prompts, echoes input, accepts `\r` or `\n`.
  Send a command, then read until the next `$ ` to sync -- command
  output may be delayed (e.g. `timer 3` sleeps before printing).
- COM8 has one holder at a time: a serial monitor (VSCode Serial
  Monitor, PuTTY) and a pyserial script cannot coexist -- the second
  opener gets Access denied.  Agree on who owns the port before
  scripting against it.
- Useful verification commands: `help`, `timer [sec]` (update-interrupt
  count), `timer cap [sec]` / `timer count [sec]` (pulse measurement on
  PA0/WK_UP -- press the button or jumper a PWM line over), `pwm [pct]
  [hz]` (TIM14_CH1/PF9, LED0 brightness = duty), `adc watch`, `button`.
- Coordinating button presses with a scripted window is flaky: prefer
  driving a known PWM into the capture pin over a jumper, or have the
  user press while a long window runs.
