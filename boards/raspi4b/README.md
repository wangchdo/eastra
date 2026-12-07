# Raspberry Pi 4B (real hardware)

Bare-metal eastra port for the Raspberry Pi 4 Model B, on the
`soc/bcm2711` SoC layer.  The image boots from an SD card through
the VideoCore firmware; no debugger is involved, the serial console
is the whole observation surface.

> Status: boots on real hardware.  Verified there: the firmware loads
> the image and enters it at EL2, the kernel drops to EL1, the PL011
> console works both ways (`help` answers), the firmware's mailbox
> reports the RAM grant, the MMU and caches come on, the 1 kHz tick
> beats at exactly 1000 ticks per second, the scheduler sleeps and
> wakes, the shell prints its prompt, `heap` validates the 969039 KB
> heap, and `test_kernel` passes every suite it carries (thread, sem,
> mm, sched, mutex, event, msgq, work, fp).  The rest of this file is the
> bring-up record and checklist -- update it as the board talks back.
>
> What *is* verified on this board is the boot layout: the same two
> firmware files and `config.txt` lines boot a mainline Linux built
> from source on it.

## How the Pi boots this image

1. The boot ROM starts the **EEPROM bootloader** (nothing to put on
   the card for this stage, and no `bootcode.bin` on a Pi 4).  Its
   `BOOT_ORDER` decides where it looks -- a lab board often tries
   USB mass storage before the SD card, and a full-size card in a
   USB reader boots the same way (`Boot mode: USB-MSD`).  Attach
   **one** bootable disk, though: with two, the bootloader takes
   whichever it enumerates first.
2. On the first FAT partition it finds, it loads `start4.elf` (+
   `fixup4.dat`), which reads `config.txt`.
3. `arm_64bit=1` + `kernel=kernel8.img`: the firmware loads the raw
   image at **0x80000** (`CONFIG_RAM_BASE`) and enters it on CPU 0
   at **EL2, non-secure**, MMU and caches off, `x0` = DTB address
   (unused here).  The other three cores never reach it.
4. `arch/arm64/head.S` parks any secondary core that does reach it,
   steps EL2 -> EL1 (rewriting the EL2 trap and interrupt-routing
   registers on the way) and runs the normal eastra boot.  The board
   hook (`system.c`) muxes GPIO14/15 to the PL011 -- the firmware
   does not; that is the operating system's job -- asks the firmware
   over its mailbox how much RAM it granted (`GET_ARM_MEMORY`), and
   turns the MMU and caches on; it cannot print yet.  What follows
   is DT-driven and the same on every board: the generated EARLY
   entries bring up the GIC and the PL011 (`dt_init_early()`), select
   the console and print the boot banner, the port reports the
   memory map, and the board's own EARLY entry prints what it found
   (the exception level, the timer, the GIC, the RAM grant).  The
   other DT instances (I2C0, I2C1, SPI0) come from the same
   `dt_init_early()`.

## Build

The first application for the bring-up is
`samples/application/hello`: a banner on the console, then three
one-second heartbeats with the tick count -- the first needs the
timer interrupt, the second its re-arm, their spacing the rate -- and
then it returns and leaves the console to the shell.

    python build.py --app hello raspi4b

Artifacts in `build/hello/`: `eastra.elf` and the SD-card image
`kernel8.img` (the ELF's load segments as a flat binary, which is
what the firmware loads at 0x80000).  Without `--app`,
`python build.py raspi4b` builds the platform checkout alone, with
the board's default `main()`, into `build/raspi4b/`; `--module` rides
samples on top, as on any board.

Before the card: QEMU 11 models the Pi 4B (`-machine raspi4b`: a
BCM2711 with a GIC-400, the firmware mailbox, the PL011 and the GPIO
bank, at the addresses `bcm2711.dtsi` names), so the same `eastra.elf`
boots there, with no firmware and no card involved:

    qemu-system-aarch64 -machine raspi4b -m 2G -smp 4 \
        -kernel build/hello/eastra.elf -nographic

(2 GB and four cores are that machine's minimums.)  Three numbers
differ from the chip, and the boot report shows each: the generic
timer counts at 62.5 MHz (54 MHz on hardware), the GIC model has 224
lines (256), and the mailbox model grants 960 MB (947 with
`gpu_mem=76`).  `test_kernel` passes there; what it cannot stand in
for is the firmware's hand-over and the real controller.

The tick runs on the **virtual timer** (`SOC_BCM2711` selects
`ARM64_TIMER_VIRT`, GIC PPI 27): on a non-secure EL1 kernel that is
the timer line this board's firmware is known to deliver.  The
physical timer's line (PPI 30, the arch default) has not been
verified here.

The kernel runs with the **MMU and caches on** (`SOC_BCM2711` selects
`ARM64_MMU`; the board hook calls `arm64_mmu_init()` once the
firmware mailbox has been used): RAM is Normal write-back memory,
everything else Device-nGnRnE, virtual equal to physical.  Strictly
ordered on purpose: as Device-nGnRE the BCM2711 loses the second of
two writes to the GIC sent back to back, and `arch_irq_connect()`
writes a line's priority and then its enable -- the tick was lost
exactly so.  Without the MMU RAM is alignment-checked Device memory,
and newlib's first 16-byte `memset()` store to an 8-byte-aligned
structure faults -- which is how the first boot on hardware ended.
The table-building and the enable sequence are covered by the host
tests `test_arm64_mmu_{pi,virt,split}` (`test/host`), one build per
memory layout.

RAM: the board under bring-up is a 4 GB model (`free` shows 3.7 GiB,
revision `c03115`), but eastra does not use the chip's RAM size.
The VideoCore firmware grants the ARM only the first GB minus its
own `gpu_mem`, and reports that through its `GET_ARM_MEMORY` tag.
`defconfig` links the image for exactly one grant -- the shipped
`config.txt` says `gpu_mem=76`, the Pi 4 default, so 947 MB (the
firmware reports 1023 MB in that GB, not 1024) -- and
the board hook checks the firmware's answer against it at boot: with
another `gpu_mem` the kernel heap would run past the grant into the
firmware's memory, and the boot log says so instead.  The DRAM above
-- 1 to 3 GB, and everything past 4 GB on the larger boards -- is
not one contiguous run on BCM2711 (the window at 0xC0000000 is
peripherals), is never touched, and is a follow-up.

`build.py --run` has nothing to run on this board (no JTAG, no
OpenOCD); it prints a pointer to the card recipe instead.

## SD card

One FAT32 partition, no rootfs.  The firmware boots the card's
**first FAT partition**; its offset and active flag do not matter.
The Pi 4 takes a **microSD** card.

One script for every host OS, `scripts/raspi4b_sdcard.py` (builds
the card from the `build/hello` image by default; `--build-dir` for
another tree).  On Windows, from an **elevated** ("Run as
administrator") terminal when the card is to be repartitioned:

    python scripts/raspi4b_sdcard.py --prepare-disk G:

`--prepare-disk` erases the whole disk behind `G:` and recreates it
as one FAT32 (LBA) partition (diskpart; automated on Windows only --
on Linux/macOS the script prints the equivalent commands).  Without
it the script only fills a card that is already FAT32:

    python scripts/raspi4b_sdcard.py G:
    python scripts/raspi4b_sdcard.py /media/$USER/bootfs

`--dry-run` prints the plan.  The script puts on the card:

| file | role |
|---|---|
| `start4.elf`, `fixup4.dat`, `bcm2711-rpi-4-b.dtb` | VideoCore firmware and the board DTB, downloaded from `raspberrypi/firmware` (cached in `.cache/pi4_firmware`; behind a proxy set `HTTPS_PROXY`) |
| `config.txt` | `boards/raspi4b/config.txt` |
| `kernel8.img` | the image |

That is all -- no `bootcode.bin` (Pi 4: the bootloader is in EEPROM),
no overlays (the kernel configures its console pins itself).  The
firmware files are deliberately not in the tree, as in NuttX and
Zephyr: the board directory holds what eastra builds and configures,
and the download cache sits in `.cache/` -- outside the build trees,
which `build.py --full` deletes.  eastra reads none of the three at
run time (its device tree is compiled in), but every boot card known
to work on this board carries them.

They come with the script: on first use it downloads them from the
`raspberrypi/firmware` repository on GitHub into `.cache/pi4_firmware/`
and reuses them from there.  To supply them by hand instead --
offline, or pinned to the release a board is known to boot -- drop
the three files into that directory first; they are also on every
Raspberry Pi OS card (`/boot/firmware/` on the running system).
`start4.elf` and `fixup4.dat` are a matched pair: take them from the
same release.

`config.txt`:

- `arm_64bit=1`, `kernel=kernel8.img`: as above.
- `enable_uart=1`: the PL011 (UART0 at 0xfe201000) on GPIO14/15 with
  its fixed 48 MHz clock.
- `uart_2ndstage=1`: start4.elf's own log on the console -- a
  bring-up aid, it ends where the kernel starts.
- `core_freq=500`: pins the core clock the I2C/SPI dividers assume.
- `gpu_mem=76`: the Pi 4 default, written down; the ARM gets the
  947 MB the image is linked for.  Not the 16 MB minimum -- that
  makes the bootloader demand the cut-down firmware
  (`start4cd.elf`), which is not on the card.

## Console

115200 8N1 on GPIO14 (TXD, header pin 8) / GPIO15 (RXD, header pin
10) plus GND (pin 6), through a 3.3 V USB-TTL adapter.  Pi TX (pin
8) goes to adapter RX.  **Leave the adapter's 5 V / VCC pin
unconnected**; the Pi is powered from its own USB-C supply.

## Bring-up: what you should see, and what it means when you don't

Power on with the card in (and no USB disk).  In order:

    (start4.elf log: a few lines, ending in "Kernel relocated to 0x80000")
    [eastra] Raspberry Pi 4 Model B boot
    arm64: MMU on, caches on: RAM 0x80000-0x3b300000 write-back, the rest device
    [eastra] raspi4b: EL1, generic timer 54000000 Hz
    gic: 256 interrupts
    [eastra] raspi4b: firmware grants 947 MB of ARM memory at 0x0

    [eastra] main_entry... (raspi4b)

    [hello] eastra says hello
    [hello] RAM at 0x80000, kernel heap 969039 KB; tick 1000 Hz
    $ [hello] beat 1/3: tick 1010
    [hello] beat 2/3: tick 2010
    [hello] beat 3/3: tick 3010
    [hello] 1000 ticks per beat at 1000 Hz -- done
    $                       <- the console is the shell's from here on

| you see | meaning | look at |
|---|---|---|
| ACT LED: 4 quick flashes | the firmware is missing -- or the bootloader wants another variant | files on the card; for `start4cd.elf not found` see the row below |
| bootloader log: `start4cd.elf not found` ... `Firmware not found`, `ERROR: 4` | `gpu_mem=16` makes the bootloader demand the cut-down firmware | keep `gpu_mem=76` as the shipped `config.txt` does, or carry `start4cd.elf` + `fixup4cd.dat` too |
| ACT LED: 7 quick flashes | the firmware misses `kernel8.img` | files on the card; `arm_64bit=1`? |
| no LED activity at all | the card does not boot | card unreadable by the Pi, no FAT partition, or a USB disk picked first |
| start4.elf log, then silence | the image never runs, or what it prints never shows: the console only comes up inside the generated EARLY phase, so a hang or a fault before that is silent -- the pin mux, the mailbox exchange or the MMU turn-on in `eas_board_init()`, or an instance's init in `dt_init_early()` (EARLY prio 0: GIC, I2C0, I2C1, SPI0, UART0) | EL2 drop (`head.S`), PL011 clock/baud (48 MHz -> IBRD 26, FBRD 3), GPIO14/15 mux, wiring (TX/RX crossed? GND?); the BCM2711 I2C / SPI init paths; the MMU's descriptors, TCR/MAIR and enable order in `arch/arm64/mmu.c` (a wrong table faults the very next instruction fetch) |
| `Raspberry Pi 4 Model B boot`, then no `main_entry` | something after the console hung: an EARLY entry of prio 2-3 (`mmu_report`, `board_report`) or `eas_boot()`'s kernel init | which line is missing says which; `kernel/init.c` |
| `raspi4b: VideoCore mailbox gave no answer` | the mailbox exchange timed out | its waits are bounded, so the boot goes on with the RAM size unverified: the property-channel exchange in `system.c` |
| `generic timer counter is not running` | the counter is halted | the counter's own enable (CNTCR); a board-hook job |
| `[hello]` banner, no beats | **console works, tick does not**: the first one-second sleep never returns | CNTHCTL access at EL1 (`head.S`), the timer PPI 27's connect in `arch_timer_init()` (`arch/arm64/timer.c`); devices must be Device-nGnRnE in `arch/arm64/mmu.c` -- as Device-nGnRE the enable write that follows the priority write is lost on this SoC |
| fewer beats than the three configured | the tick fired once and did not re-arm | `arch_timer_rearm()` |
| all three beats, but the rate line is far from 1000 ticks per beat | the tick runs at the wrong rate | CNTFRQ as the board hook prints it, `arch_timer_init()` |
| the beats and the `$ ` prompt, but no reply to `help` | RX path: pin mux, adapter TX, stale FIFO | wiring, `uart_pl011` RX |
| `unknown trap: ESR=<n>`, then `exception: EC=<n> @ pc=...` | a synchronous fault; the two lines say what and where | EC 0x25 with ISS 0x21 in the ESR = alignment fault on a load/store (only while the MMU is off: then every access is Device-type and must be aligned); 0x07 = trapped FP/SIMD; 0x18 = trapped system register access |

Notes:

- Lines from the bootloader and from start4.elf come before the
  eastra banner (`BOOT_UART=1` in the EEPROM config,
  `uart_2ndstage=1` in `config.txt`).  When the banner does not
  appear, read them first: they say which file was missing.  start4.elf
  also leaves the PL011 at another baud rate (`Set PL011 baud rate to
  103448.3 Hz`) as it hands over; the driver re-programs it.
- The MMU and caches come on at the end of the board hook
  (`ARM64_MMU`).  Anything that later shares memory with the
  VideoCore firmware -- another mailbox exchange, a framebuffer --
  has to flush for it from then on; the RAM-size exchange is done
  before, for that reason.
- CNTFRQ is read at runtime (54 MHz on BCM2711), so the tick needs
  no board constant.

## Not exercised on hardware yet

The I2C / SPI drivers beyond their init -- the init runs on hardware
at every boot, through `dt_init_early()`, but no transfer has been
made yet, and before one can mean anything their pins have to be
routed: the board hook only muxes the console pins, so I2C1's
GPIO2/3 and SPI0's GPIO7..11 still have to be switched to ALT0 (the
firmware does not do it, and neither do the drivers).  The GPIO
driver beyond the console pins, USB (no driver).  Nothing is attached
to the I2C bus yet; the `i2c` command's 0x48 demo expects a sensor
only the former QEMU model provided.  (What is known of I2C on
hardware: the `i2c` scan of that empty, unmuxed bus returns after its
112 probes without hanging, with 0 devices.)

Secondary cores are out of scope by design: the kernel is
single-core, the firmware releases CPU0 alone, and `head.S` parks
any other core that reaches it.  SMP is a follow-up.
