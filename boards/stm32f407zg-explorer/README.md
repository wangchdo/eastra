# STM32F407ZG-Explorer (on-hardware notes)

Hardware notes and debug loop for the ALIENTEK Explorer V3
(STM32F407-compatible part).

## Board-to-PC wiring

- **ST-Link (USB)**: SWD flash/debug via OpenOCD.
- **USB-serial (onboard CH340)**: console/shell on **COM8, 115200 8N1**.
- **Ethernet**: direct cable to the lab Raspberry Pi (`192.168.10.1` on
  its wired NIC).  The board acquires its address over DHCP from the
  Pi's `dnsmasq` at boot, with static fallback `192.168.10.10` when no
  server answers.
  - The Pi also rides Wi-Fi as `pi.local` (`ssh pi`).
  - Pi-side peers live in `~/code/eastra-netpeer/`
    (`python3 test_net_helper.py --board-ip 192.168.10.10 --bind-ip 192.168.10.1`
    backs `test_tcp` / `test_socket`).
  - The Pi's `chronyd` serves UDP/123 for SNTP
    (`allow 192.168.10.0/24` in `/etc/chrony/chrony.conf`) -- nothing to
    run by hand for a time peer.

## Build, flash, and boot

Build first:

```sh
python build.py --build stm32f407zg-explorer
```

Then from `build/stm32f407zg-explorer/`:

```sh
openocd -f interface/stlink.cfg -f target/stm32f4x.cfg \
    -c "program eastra.elf verify" \
    -c "reset halt" \
    -c "resume [expr [mrw 0x08000004] & ~1]" \
    -c "shutdown"
```

## Hardware and OpenOCD gotchas

- **Warm resets can leave the ETH DMA dead until power cycle**:
  `reset halt` + `resume` (the flash recipe) sometimes boots with the
  ETH DMA register window unresponsive -- every TX descriptor stays
  `OWN`, `netstress tx` reports `"N/20 sent, 20-N failed"` and DHCP
  times out, while a byte-identical image works fine after a power
  cycle.  After **any** reflash, power-cycle the board before judging
  network behavior (clone-silicon reset-domain quirk).
- **The ETH DMA cannot fetch frame data from the FSMC SRAM window**:
  placing TX/RX frame buffers in `.ext_ram` (even with descriptor rings
  kept internal) wedges the DMA engine -- nothing leaves the wire, cold
  boot or not.  DMA buffers stay in internal RAM; CPU-only nbuf/memp
  pools are the network memory that may live in `.ext_ram`
  (`CONFIG_NET_MEMP_POOLS_IN_EXT_RAM`).
- **`reset run` bricks the boot**: the part vectors into the system
  bootloader on every warm reset regardless of `BOOT0`.  Always
  `reset halt` then `resume` at the flash reset vector (read live from
  `0x08000004`, Thumb bit masked) -- see `boards/stm32f407zg-explorer/CMakeLists.txt`
  `flash` target.
- **OpenOCD paths and stderr**: config files resolve relative to CWD
  (run from the build directory or pass absolute paths).  Its banner and
  `mdw` output go to **stderr** -- scripts must read stderr.
- **Reset-only OpenOCD sessions need `-c init`**: `program` inits
  implicitly, but a bare `reset halt` fails with
  `"invalid command name reset"`.
- **RAM ceiling with LVGL**: `build.py --app lvgl_studio` plus the whole
  `samples/commands` group overflows RAM by ~4 KB; ride single commands
  instead (`--module samples/commands/ping`).
- **Live register peeks**: `-c init -c "mdw <addr>"` works without
  halting -- useful for IDR pin sampling and verifying driver writes.
  Each OpenOCD session costs ~0.5 s, so wall-clock sampling is coarse.
- **`gpio get <pin>` side effect**: re-muxes the pin as GPIO input and
  breaks any peripheral AF using it (PWM, capture) until the next
  reboot.

## Serial shell interaction

- `pyserial` is installed.  The shell prints `$ ` prompts, echoes input,
  and accepts `\r` or `\n`.  Send a command, then read until the next
  `$ ` to sync -- output may be delayed (e.g. `timer 3` sleeps before
  printing).
- **COM8 has one holder at a time**: a serial monitor (MobaXterm,
  VS Code Serial Monitor, PuTTY) and a pyserial script cannot coexist;
  the second opener gets Access Denied.  Agree on who owns the port
  before scripting against it.
- Useful verification commands: `help`, `timer [sec]` (update-interrupt
  count), `timer cap [sec]` / `timer count [sec]` (pulse measurement on
  `PA0/WK_UP`), `pwm [pct] [hz]` (`TIM14_CH1/PF9`, LED0 brightness =
  duty), `adc watch`, `button`.
- Coordinating button presses with a scripted window is flaky: prefer
  driving a known PWM into the capture pin over a jumper, or have the
  user press during a long window.
