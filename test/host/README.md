# eastra host-side tests

Host-compiled unit tests for the eastra kernel utilities and
subsystems. Each test binary links a small subset of the real project
sources and exercises them through their public headers.

## Prerequisites

- CMake >= 3.13
- A host C compiler (gcc/clang)
- `make` (or any generator CMake supports)

## Build

```sh
cd test
mkdir -p build && cd build
cmake ..
make
```

## Run

Run all tests via CTest:

```sh
ctest --output-on-failure
```

Or run a specific test binary directly:

```sh
./test_string
./test_heap
./test_ringbuf
./test_thread
```

## Available tests

| Binary          | Covers                                             |
|-----------------|----------------------------------------------------|
| `test_string`   | `lib/libc/eas` mem*/str* implementations           |
| `test_heap`     | `lib/heap` segregated-fit allocator                |
| `test_ringbuf`  | `lib/utils/ringbuf` ring buffer                    |
| `test_mlist`    | `include/eas/mlist.h` doubly-linked list           |
| `test_dlist`    | `include/eas/dlist.h` slim doubly-linked list      |
| `test_slist`    | `include/eas/slist.h` singly-linked list           |
| `test_thread`   | `kernel/sched` + `kernel/thread` sleep/priority    |
| `test_sem`      | `kernel/sem` semaphore init/take/give/wake         |
| `test_event`    | `kernel/event` event flags                        |
| `test_msgq`     | `kernel/msgq` message queue                       |
| `test_stack_guard` | `kernel/thread` + `kernel/sched` thread stack guard: painted on create, detected byte by byte, undersized stacks refused |
| `test_arm64_mmu_pi`, `_virt`, `_split` | `arch/arm64/mmu.c` page tables and MMU enable sequence, one build per memory layout (BCM2711, QEMU virt, RAM across a 1 GB boundary) |

## Host stand-ins

The tests run the real kernel and library sources against small
stand-ins for what only a target has:

- `include/arch_irq.h`, `include/sysreg.h`, `arch_stub.c`: the
  architecture layer (interrupt state, the context-switch hooks, the
  arm64 system registers as recorders).
- `log_stub.c`: the log subsystem's `eas_log_emit()`.  The real one
  brings a drain thread, the console and a shell command with it.

`host_defconfig` seeds the Kconfig.  It turns the workqueue off:
`eas_kernel_init()` would otherwise start the workqueue thread, which
on the host never gets to run -- and so never blocks -- while the
kernel tests assume the threads they create are the only ones the
scheduler chooses between.

## Clean

```sh
rm -rf build
```
