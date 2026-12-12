# System Invariants

Non-negotiable rules learned from architecture constraints, reference
RTOS comparisons, and real-hardware failures.  Keep this list short and
factual; add an entry whenever a subtle bug or review uncovers a rule
that reading a single file would miss.

## Kernel and build

- **No floating point in `kernel/`**: FP/SIMD support is optional via
  Kconfig and confined to `arch/`; core kernel code must never emit
  FP/SIMD instructions.
- **`WHOLE_ARCHIVE` for unreferenced hooks**: any library defining
  `EAS_SYS_INIT` entries or a strong `main()` override must be linked
  `WHOLE_ARCHIVE` (see `docs/boot-init.md`).
- **LF line endings everywhere**: `.gitattributes` enforces `eol=lf` for
  all text files across Windows and Linux.

## Mutex and scheduler (`kernel/mutex.c`, `kernel/sched.c`, `kernel/thread.c`)

- **Direct handover on release**: a mutex with waiters is never left
  without a holder.  Release transfers ownership directly to the first
  waiter of the highest priority (`mutex_hand_over()`).
- **No cached waiter priority**: holder priority is always recomputed
  from live wait queues; inheritance and priority drops propagate up the
  chain of held-and-waited-for mutexes.
- **Base vs effective priority**: `eas_thread_set_priority()` updates
  base priority (`init_priority`); `kthread_set_effective_priority()`
  updates what the scheduler sees (`sched_priority`).
- **Deadlock refusal**: any lock that would close a wait cycle returns
  `-EDEADLK` immediately (`kmutex_would_deadlock()`), including timed
  locks.
- **Waiter withdrawal**: every scheduler path that removes a thread from
  a wait queue without granting the lock (`wait_dequeue()` in
  `kernel/sched.c`: timeout, delete, wake) must call
  `kmutex_waiter_withdraw()` so the holder's priority is recomputed.

## ARM64 (`arch/arm64/mmu.c`)

- **Devices must be `Device-nGnRnE` (MAIR `0x00`), never `Device-nGnRE`**:
  under posted `Device-nGnRE`, back-to-back writes to BCM2711 GIC-400
  lose the second write (`arch_irq_connect()` writes priority then
  enable, silently dropping the enable).  QEMU does **not** reproduce
  this; only real Raspberry Pi 4B hardware catches it.
- **MMU and non-coherent firmware order**: turn the MMU on before C
  library unaligned/16-byte accesses (`memset()` faults on unaligned
  Device memory on real hardware), and complete VideoCore mailbox
  exchanges before RAM becomes cacheable.

## Board and resource constraints

- **`qemu/b-l475` 96 KB RAM budget**: `CONFIG_RAM_SIZE=98304`.  Every
  static test thread stack directly shrinks the `test_kernel` heap and
  can break `test_mm` / `test_aligned_alloc`.  Reuse shared helper
  stacks in `test/target/kernel_test/`.
- **`stm32f407zg-explorer` ETH DMA**: TX/RX frame buffers must stay in
  internal RAM (`.ext_ram` wedges DMA); flash warm-resets require
  `reset halt` + `resume` at the vector, and network verification
  requires a power cycle (see `boards/stm32f407zg-explorer/README.md`).
