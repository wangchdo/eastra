# Independent Review Checklist

Use this checklist for non-trivial changes (kernel, arch, drivers, build
system, concurrency) before asking the user to commit.

Run the review in a **fresh, read-only context** (e.g. an independent
subagent that did not write the diff): report findings only, do not edit
files during the review pass.

## Severity tiers

- **Blocking**: correctness bugs, invariant violations, architectural
  boundary leaks, weakened tests, or missing verification.  Must be
  resolved before committing.
- **Nit**: clarity, naming, or minor simplification suggestions.  Cap at
  5 per review; never block on style nits already covered by
  `scripts/check_style.py`.

## Review passes

1. **Architecture & boundaries (`ARCHITECTURE.md`)**
   - Did the change respect layer directions and public/private header
     boundaries?
   - Does `python scripts/check_repo.py` pass cleanly?
   - Are SoC facts in `soc/`, board wiring in `boards/`, and app policy
     out of board `defconfig`?

2. **System invariants (`docs/invariants.md`)**
   - No FP/SIMD in `kernel/`; `WHOLE_ARCHIVE` on new `EAS_SYS_INIT` or
     `main()` libraries.
   - Mutex/scheduler invariants intact (direct handover, live priority
     recompute, chain propagation, `-EDEADLK`, `wait_dequeue()` withdraw).
   - ARM64 MMIO remains `Device-nGnRnE`; `qemu/b-l475` 96 KB RAM budget
     not eroded by unnecessary static stacks.

3. **Embedded & concurrency safety**
   - Critical sections / IRQ locks paired on every exit path, including
     early returns and error paths.
   - No sleeping, heap allocation, or unbounded work inside ISR context.
   - 32-bit and 64-bit width/alignment safe across `riscv32`, `riscv64`,
     `arm`, and `arm64`.
   - MMIO / DMA ordering and barriers sound on real silicon, not just QEMU.

4. **Test-loop integrity**
   - Were any existing assertions, timeouts, or test expectations relaxed
     to make a failing test pass?  If a test file changed, verify the
     justification is explicit and sound.
   - Are failure paths and edge cases exercised by host or target tests?

5. **Minimalism**
   - Is every new public API, Kconfig symbol, or abstraction strictly
     necessary for the stated goal?

## Compound step

When a review uncovers a generalizable rule or recurring bug class, add
a concise entry to `docs/invariants.md`, `ARCHITECTURE.md`, or
`scripts/check_repo.py` so future changes inherit the lesson automatically.
