# Agent Guide

Short entry map for working in `eastra`.  Keep this file concise (~100
lines); put deep explanations in `docs/` or `boards/<board>/README.md`.

## Map

| Topic | Where to read |
|---|---|
| Layer boundaries & forbidden edges | `ARCHITECTURE.md` |
| Independent review checklist | `REVIEW.md` |
| System & hardware invariants | `docs/invariants.md` |
| Project overview & layout | `README.md` |
| Defconfig, `MODULES`, samples | `docs/configuration.md` |
| Boot init (`EAS_SYS_INIT`), DT, `main()` | `docs/boot-init.md` |
| External apps & `manifest.yaml` | `docs/external-content.md` |
| nRF5340 DK Bluetooth | `docs/nrf5340dk-bluetooth.md` |
| Raspberry Pi 4B bring-up & QEMU | `boards/raspi4b/README.md` |
| STM32F407ZG wiring, OpenOCD, gotchas | `boards/stm32f407zg-explorer/README.md` |

## Commands

- **Build**: `python build.py [--full] [--build] [--run] <board>`
  - Boards: `qemu/arm64`, `qemu/b-l475`, `qemu/riscv32`, `qemu/riscv64`,
    `raspi4b`, `stm32f407zg-explorer`, `nrf5340dk`.
  - Shorthand flags: `--qemu_arm64`, `--qemu_l475`, `--qemu_rv32`,
    `--qemu_rv64`, `--raspi4b`, `--stm32` (pass as flags, e.g.
    `python build.py --qemu_arm64`; bare `qemu_arm64` fails).
  - Switching boards or `--app` in an existing build tree requires
    `--full`.
- **Unified verification**:
  - Style + architecture/invariant/doc checks: `python scripts/verify.py --style`
    (or `python scripts/check_repo.py` and `python scripts/check_style.py --diff`).
  - Host unit tests (auto-WSL on Windows): `python scripts/verify.py --host`.
  - All QEMU targets (`test_kernel`): `python scripts/verify.py --qemu all --build`.
  - Everything at once: `python scripts/verify.py --all --build`.
  - Real hardware: `python scripts/verify.py --hw nrf5340dk --port COM7 --build --flash`.
- **Style header**: `/*`, ` * Copyright (c) <year> <owner>`,
  ` * SPDX-License-Identifier: Apache-2.0`, ` */` (one space before each
  `*`; do not copy older two-space headers).

## Verification

Run checks yourself before reporting a task done.

- **Shared / kernel changes**:
  1. `python scripts/verify.py --all --build` (style, repo invariants,
     host CTest, all 4 `boards/qemu/` targets + `raspi4b` under QEMU;
     also run network tests when net/drivers are touched).
  2. Run on connected real hardware (`nrf5340dk`, `stm32f407zg-explorer`,
     `raspi4b`) as available.
- **Arch-confined changes** (e.g. only under `arch/arm64/`): run
  `--style`, `--host`, and the matching QEMU target(s) + real hardware.
- **Non-trivial changes**: run a fresh-context read-only review against
  `REVIEW.md` before asking to commit.
- **Protect the test loop**: when a test fails, fix the code.  Never
  weaken assertions or relax a test to pass without explicit user
  approval and a documented reason.

## Commit policy

- **Never commit automatically.** Finish work, report verification
  results, and wait for explicit confirmation per commit.
- Format: `<subsystem>: <summary>` (e.g. `kernel: ...`, `arch/arm64: ...`),
  explanatory body, and `git commit -s`
  (`Signed-off-by: Chengdong Wang <wangcd91@gmail.com>`).
- Optional local hook: `git config core.hooksPath .githooks` enables
  `.githooks/commit-msg`.
- Do not push unless explicitly asked.  Leave untracked user design
  notes (such as `docs/arm64-smp.md`) untouched.

## Working rules & gotchas

- **Minimalism**: keep diffs minimal and every new API/Kconfig option
  justified.  Compare non-trivial kernel/concurrency trade-offs against
  reference RTOSes (Zephyr, NuttX, FreeRTOS) first.
- **`--fix-c` on Windows writes CRLF**: `scripts/check_repo.py` catches
  CRLF on modified files; restore LF before committing.
- **nRF5340 DK serial**: JLink CDC UART occasionally drops a character;
  `verify.py --hw` retries automatically.
- **Serial port ownership**: COM7 / COM8 allow one holder at a time; if
  Access Denied, report it rather than killing the user's terminal.
- **`qemu/b-l475` RAM**: only 96 KB; avoid adding static test thread
  stacks that starve the `test_mm` heap.
