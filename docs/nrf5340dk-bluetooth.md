# nRF5340DK dual-core build & flash guide (eastra + NimBLE Bluetooth)

This document describes how to bring up a complete dual-core
Bluetooth development environment on the nRF5340DK:

```
┌─ Application Core (Cortex-M33) ─────────────┐   ┌─ Network Core ───────────────┐
│ eastra + NimBLE Host (bleprph sample)       │   │ NCS hci_ipc firmware         │
│                                             │   │ (SoftDevice Controller)      │
│  subsys/bluetooth/nimble/                   │   │                              │
│    npl/npl_os_eas.c    NPL OS adaptation    │◄──┤ RPMsg static vrings (openamp)│
│    transport/hci_rpmsg.c RPMsg HCI transport┼─IPC─► endpoint "nrf_bt_hci"      │
│                                             │ch0 │                              │
│  shared RAM 0x20070000–0x2007FFFF (64 KB)   │ch1 │ HCI frames = H4 format       │
└─────────────────────────────────────────────┘   └──────────────────────────────┘
```

- The app core runs **eastra + NimBLE Host** (the Bluetooth
  subsystem, `subsys/bluetooth/`)
- The net core runs **Nordic's stock hci_ipc firmware** (BLE
  Controller, from the nRF Connect SDK)
- The cores exchange HCI packets over the IPC peripheral
  (16-channel doorbells) + shared RAM (RPMsg static vrings)
- eastra's board bring-up (`boards/nrf5340dk/system.c`) starts the
  shared clocks (LFCLK on the 32 kHz crystal / 32 MHz crystal, with
  the load capacitors both crystals need -- the DK carries none on the
  board) and marks the net core's bus access as Secure (SPU
  EXTDOMAIN) -- prerequisites for the net core firmware to run at all
  and for its radio to land on frequency (see 6.4).  Releasing the net core
  (`RESET.NET.FORCEOFF`) is done by the generic RPMsg subsystem
  (`subsys/ipc`) via `mailbox_release_peer()` when the link comes
  up, guaranteeing the net core starts with the shared memory
  zeroed and republished

---

## 1. Requirements

| Tool | Purpose | Reference on this machine |
|------|---------|--------------------------|
| Arm GNU Toolchain (`arm-none-eabi-gcc`) | app core build | 13.x+, on PATH |
| CMake + Ninja | app core build | 3.24+ |
| Python 3 + kconfiglib + jinja2 + pyyaml + pyserial | eastra build / serial | `pip install kconfiglib jinja2 pyyaml pyserial` |
| dtc (device tree compiler) | eastra devicetree | on PATH |
| nRF Connect SDK v3.4.1 | net core (hci_ipc) sources | `C:\repos\ncs\v3.4.1` (west workspace) |
| NCS toolchain | west build environment | `C:\ncs\toolchains\...`, see activation below |
| SEGGER JLink (>= V8) | flashing (on-board JLink OB) | `C:\Program Files\SEGGER\JLink_V924a\JLink.exe` |
| USB cable x 1 | to the DK **debug port** (JLink OB + dual VCOM serial) | - |

### 1.1 eastra external content root

```
C:\repos\easproject\           <- external root = manifest directory
├── manifest.yaml              <- single source of truth: platform/projects(name/url/rev/path)/apps
├── apps\
│   └── ble_demo\              <- demo product app (declared in the manifest)
├── eastra\                    <- platform checkout (build entry, platform.path)
└── third_party\
    ├── fatfs\
    └── mynewt-nimble/         <- NimBLE sources (managed by repos.py at the pinned rev)
```

Multi-repository management (clone / status / align pins):

```powershell
python C:\repos\easproject\eastra\scripts\external\repos.py `
        C:\repos\easproject\manifest.yaml status    # per repo: ok/mismatch/dirty/missing
python C:\repos\easproject\eastra\scripts\external\repos.py `
        C:\repos\easproject\manifest.yaml fetch --force  # clone missing + align pins (resets local changes)
```

**Build from the platform checkout, pointing at the manifest with
`-DMANIFEST`** (the manifest's apps merge in automatically; no
product CMake needed):

```powershell
cmake -S C:\repos\easproject\eastra -B C:\repos\easproject\build\nrf5340dk `
      -DBOARD=nrf5340dk -GNinja -DMANIFEST=C:\repos\easproject\manifest.yaml `
      -DMODULES="samples/application/bleprph"
cmake --build C:\repos\easproject\build\nrf5340dk
```

> The Bluetooth subsystem (`CONFIG_BLUETOOTH`) requires the clone
> the manifest points at; when missing, CMake fails with a hint to
> manage it via repos.py.  (When building inside the eastra repo
> with `build.py`, pass `--ext C:\repos\easproject\manifest.yaml`.)

### 1.2 NCS environment activation (for net core builds)

The NCS workspace root (`C:\repos\ncs\v3.4.1`) carries an
`activate.ps1`:

```powershell
cd C:\repos\ncs\v3.4.1
. .\activate.ps1               # dot-source; the variables live in this session
```

---

## 2. Application core: eastra build & flash

### 2.1 Configure + build

```powershell
cd C:\repos\easproject
cmake -B build/nrf5340dk -DBOARD=nrf5340dk -GNinja -DMODULES="samples/application/bleprph"
cmake --build build/nrf5340dk
```

Artifact: `build/nrf5340dk/eastra.elf`

Notes:

- `-DMODULES="samples/application/bleprph"` pulls in the Bluetooth
  peripheral sample (the `bt` shell command; the sample's
  `prj.conf` enables `CONFIG_BLUETOOTH=y`)
- With Bluetooth on, the linker script automatically shrinks kernel
  RAM to `0x20070000` (below the shared memory); with it off, the
  full 512 KB returns -- no manual adjustment
- Key settings (the `Bluetooth` menu in menuconfig): shared memory
  base/size (`BT_HCI_IPC_SHM_BASE/SIZE`, default
  `0x20070000/0x10000`, must match the net core firmware), thread
  stacks/priorities.  The RPMsg buffer size and IPC channel numbers
  are wire-protocol constants fixed by the peer firmware
  (`BT_RPMSG_*` in `hci_rpmsg.c`), not configuration

### 2.2 Flash (app core)

```powershell
cmake --build build/nrf5340dk --target flash
```

The flash target picks the tool by priority **nrfjprog -> JLink ->
pyocd**, device `nrf5340_xxaa_app`.  This machine uses JLink
(`C:\Program Files\SEGGER\JLink*`); the equivalent manual command:

```powershell
& "C:\Program Files\SEGGER\JLink_V924a\JLink.exe" `
    -device nrf5340_xxaa_app -If swd -Speed 4000 -NoGui 1 `
    -CommandFile flash_app.jlink     # loadfile eastra.elf; r; g; qc
```

---

## 3. Network core: hci_ipc firmware build & flash

### 3.1 Build (inside the NCS workspace)

```powershell
cd C:\repos\ncs\v3.4.1
. .\activate.ps1

# default = SoftDevice Controller (recommended, prebuilt stack)
west build -b nrf5340dk/nrf5340/cpunet `
    -d build-hciipc zephyr\samples\bluetooth\hci_ipc --pristine=always
```

Artifact: `build-hciipc\hci_ipc\zephyr\zephyr.hex` (and `.elf`)

Optional variants:

```powershell
# Zephyr open-source link layer instead of the prebuilt SDC
west build -b nrf5340dk/nrf5340/cpunet -S bt-ll-sw-split `
    -d build-hciipc-sw zephyr\samples\bluetooth\hci_ipc --pristine=always

# Debug build: net core console logging on VCOM1 (needs bigger
# stacks; the default 512B overflows).  dbg-console.conf needs
# CONFIG_SERIAL/UART_CONSOLE/LOG_MODE_IMMEDIATE +
# CONFIG_MAIN_STACK_SIZE=2048 + CONFIG_SYSTEM_WORKQUEUE_STACK_SIZE=1536
west build -b nrf5340dk/nrf5340/cpunet -S bt-ll-sw-split `
    -d build-hciipc-dbg zephyr\samples\bluetooth\hci_ipc --pristine=always `
    -- -DEXTRA_CONF_FILE="C:\path\to\dbg-console.conf"
```

### 3.2 Flash (net core)

```powershell
west flash -d build-hciipc
```

west flash goes through nrfutil (device `nrf5340_xxaa_net`) and
resets the net core when done.

**On readback-protection (AP-Protect) errors**:

```powershell
west flash --recover -d build-hciipc
```

> WARNING: **`--recover` erases both cores' flash entirely**
> (including the app core firmware) -- reflash the app core
> afterwards (see 2.2).

### 3.3 Manual JLink flashing (net core, optional)

A powered-down net core (an app core reset re-asserts
`RESET.NET.FORCEOFF`) has its SWD access port closed -- JLink
cannot connect directly.  Order: release FORCEOFF via the app
core, then flash the net core:

`release.jlink`:
```
si swd
speed 1000
device nrf5340_xxaa_app
connect
w4 0x50005614 0        # RESET.NET.FORCEOFF = 0 (power the net core)
qc
```

`flash_net.jlink`:
```
si swd
speed 1000
device nrf5340_xxaa_net
autoconnect 1
loadfile C:/repos/ncs/v3.4.1/build-hciipc/hci_ipc/zephyr/zephyr.elf
qc
```

```powershell
& "C:\Program Files\SEGGER\JLink_V924a\JLink.exe" -If swd -Speed 1000 -NoGui 1 -CommandFile release.jlink
Start-Sleep 1
& "C:\Program Files\SEGGER\JLink_V924a\JLink.exe" -If swd -Speed 1000 -NoGui 1 -CommandFile flash_net.jlink
```

---

## 4. Recommended flash order (full dual-core refresh)

```powershell
# (1) flash the net core (note: west flash also resets the whole board)
cd C:\repos\ncs\v3.4.1
. .\activate.ps1
west flash -d build-hciipc            # if --recover was needed, continue to (2)

# (2) flash the app core (its reset force-offs the net core; the
#     transport releases it at `bt init`)
cd C:\repos\easproject\eastra
cmake --build build/nrf5340dk --target flash
```

Notes:

- The per-core order is not strict (`bt init` on the app core
  releases and cold-boots the net core), but the board's **final
  state** should always be "app core flashed or reset last", so the
  shared-memory initialization flow is clean
- Every app core reset re-force-offs the net core; that is by
  design (`RESET.NET.FORCEOFF` resets to 1), released at `bt init`

---

## 5. Running and verification

### 5.1 Serial

The DK's debug USB port enumerates two CDC serial ports (COM6/COM7
here; identified as "JLink CDC UART Port" in Device Manager):

| Port | Wired to | Purpose |
|------|----------|---------|
| VCOM0 (here COM7) | app core UARTE0 (P0.20/P0.22) | eastra console/shell, **115200 8N1** |
| VCOM1 (here COM6) | net core UARTE0 (P1.01/P1.00) | only the dbg hci_ipc build logs here |

> If neither port shows data: confirm the cable is on the **debug
> port** (JLink OB) and the baud rate is 115200.

### 5.2 Starting Bluetooth

The sample is an application sample: it brings the host up from
`main()` at boot, so there is nothing to start by hand.  Right after
reset the console shows the whole bring-up -- the log lines carry the
tick in seconds, the level and the module:

```
[eastra] nrf5340dk boot (armv8-m, 128 MHz)
[eastra] main_entry... (armv8-m)
$ [0.003] <I> bt_hci: network core released
[0.003] <I> bt: NimBLE host initialized
[0.003] <I> bleprph_svc: svc 0x1800 start_handle=1
[0.004] <I> bleprph_svc: svc 6e400001-b5a3-f393-e0a9-e50e24dcca9e start_handle=6
[0.004] <I> bleprph_svc: svc ea5a0001-b5a3-f393-e0a9-e50e24dcca9e start_handle=12
[0.004] <I> bleprph: host started, waiting for controller sync...
[0.047] <I> ipc: endpoint 'nrf_bt_hci' bound (addr 0x400)  <- RPMsg handshake done
[0.312] <I> bleprph: synced, addr c4:df:06:07:0c:ee       <- controller sync
[0.378] <I> bleprph: advertising as 'eastra'               <- advertising
```

The three `bleprph_svc` lines are the GATT table the host built: GAP
(0x1800), the Nordic UART Service and the eastra demo service (see
5.3).  The address is random static and changes on every power-up, so
look the device up by name.  The name travels in the scan response: a
passive scanner sees only the address, an active one (every phone app,
`ble-demo scan` on the Raspberry Pi) the name as well.

`<W> bleprph: host reset: 19` repeating instead means the controller
never answered (19 = `BLE_HS_ETIMEOUT_HCI`): see 6.1.

A connection logs its whole life cycle as `bleprph` lines: `connect:
<peer address> (addr type 1)`, `conn params: itvl=39 (48 ms)
latency=0 timeout=42` (the result of the 30..50 ms the sample asks
for; `conn params: central asks ...` is the central proposing its own
values, which the sample accepts), `mtu: 247` (the negotiated ATT
MTU), one `bleprph_svc: subscribe handle=10 notify=1 indicate=0` per
CCCD write, `bleprph_svc: indication on handle 22 acknowledged` when
the client confirms an indication, and on release

```
[7739.707] <I> bleprph: disconnect: reason=531, restarting advertising
[7739.773] <I> bleprph: advertising as 'eastra'
```

(531 = `BLE_HS_ERR_HL_BASE` + 0x13 remote user terminated: the peer
closed the link.)

Command overview:

| Command | Effect |
|---------|--------|
| `bt init` | bring up host + release net core + establish the link (a no-op once the sample did it at boot) |
| `bt adv on` / `bt adv off` | manual advertising control (refused until the controller is synced) |
| `bt info` | init/sync/adv state, the counters (NUS bytes/writes, demo value, heartbeats, indications, sink bytes) and, while connected, the handle, MTU and what the client subscribed to |
| `bt nus <text>` | push one line through NUS TX (needs a client subscribed to TX) |
| `bt demo get` / `bt demo set <0-1000>` / `bt demo indicate` | read or change the demo service's value (notified to subscribers) and send an indication |

`bt info` on a connected board, with the client subscribed to NUS TX:

```
$ bt info
[bt] initialized=1 synced=1 advertising=0 name='eastra'
[bt] nus rx: 13 bytes in 1 writes; demo value=0 heartbeat=7739 indications=0 sink=0 bytes
[bt] conn=0 mtu=247 subscriptions: nus_tx=1 value=0 heartbeat=0 indicate=0
```

What the stack does on its own -- controller sync, host resets,
connect/disconnect, parameter updates, MTU, subscriptions -- arrives
from the host thread's callbacks and is logged as the `bleprph`
module (the service's own lines as `bleprph_svc`;
`CONFIG_SAMPLE_BT_BLEPRPH_LOG_LEVEL`; `log level bleprph wrn` hides
the informational lines).  The `bt` command's replies are plain
printk and are never filtered.

### 5.3 Phone verification

Install **nRF Connect for Mobile** (or LightBlue) -> scan -> find
**`eastra`** -> connect.  The console logs `connect: ...` followed by
the parameter and MTU lines, and on release `disconnect: reason=...,
restarting advertising`; advertising restarts automatically after
disconnect.  The GATT table the phone lists:

| Service | Characteristic | What it does |
|---------|----------------|--------------|
| Generic Access (0x1800) | Device Name, Appearance | standard |
| Nordic UART Service (6E400001-...) | NUS RX (6E400002, write) | everything written here comes back out of NUS TX |
| | NUS TX (6E400003, notify) | the echo; subscribe first, then write "abc" to RX and "abc" arrives on TX |
| eastra demo service (EA5A0001-...) | EA5A0002, read | a string |
| | EA5A0003, read/write/notify | a uint32 in 0..1000; write 2000 and the write fails with application error 0x80 |
| | EA5A0004, notify | a counter, one notification per second while subscribed |
| | EA5A0005, indicate | an indication every tenth heartbeat; the phone has to acknowledge it (it does by itself) |
| | EA5A0006, write without response | a byte sink; reading it fails with Read Not Permitted |

The same table, with the handles, comes out of the Raspberry Pi
side with `ble-demo gatt eastra -v` (pi4-bringup lab11).

From the board's side, `bt nus hello` shows up as a TX notification
on the phone, `bt demo set 42` as a value notification, `bt demo
indicate` as an indication followed by `bleprph_svc: indication on
handle 22 acknowledged`.

> The current configuration has no pairing/encryption (NimBLE SM
> needs mbedTLS, not vendored in this tree): advertising,
> connection and GATT discovery all work; connections are
> unencrypted.

---

## 6. Troubleshooting (field-tested)

### 6.1 bleprph repeatedly logs `host reset: 19`

`19 = BLE_HS_ETIMEOUT_HCI`: HCI commands go unanswered.  Check in
order:

1. **Is the net core firmware running?** After boot the console shows
   `<I> bt_hci: network core released`; a missing
   `<I> ipc: endpoint 'nrf_bt_hci' bound` usually means the net core
   did not come up or the vrings are dead
2. **Shared clocks (the most common cause)**: the nRF5340's LF/HF
   clock sources and the SPU security domains belong to the app core.
   The LFCLK source both cores request is the **LFXO** (`LFCLKSRC = 2`
   in the nRF5340 encoding 1 = LFRC / 2 = LFXO / 3 = LFSYNT -- the
   nRF52's 0/1/2 does not apply), and out of reset the XL1/XL2 pins
   (P0.00/P0.01) are application-core GPIO: until the app core routes
   them to the LFXO and selects the load capacitors
   (`lfxo_init()` in `boards/nrf5340dk/system.c`, as Zephyr's
   `soc_early_init_hook()` does) the crystal never oscillates, and the
   net core firmware hangs forever in its own pre-kernel clock init
   (symptom: net core idles, `z_main_thread` all zeros, **no console
   output at all** even from the `-dbg` build, never touches the
   shared memory).  Tell-tale on the net core: `LFCLKRUN = 1`,
   `LFCLKSTAT = 0`, `EVENTS_LFCLKSTARTED = 0`, RTC0/RTC1 counters
   frozen.  The routing survives a soft reset, which is why the
   combination "Zephyr image, then J-Link flash of eastra" worked
   while a power cycle alone broke it.  A cold crystal needs
   0.1..1 s from `TASKS_LFCLKSTART` to `EVENTS_LFCLKSTARTED`
3. **Net core AP-Protect**: `west flash` reports readback
   protection -> `--recover` and reflash both cores
4. **JLink observation** (the net core must be powered, FORCEOFF=0,
   to connect):
   - Shared memory snapshot: `savebin shm.bin 0x20070000 0x10000`
     (from the app core side); the RX vring used index
     (0x2007824C) stuck at 0 = the net core never sent
   - Net core live debugging: halt, `regs`, and resolve against
     `zephyr.map`/`addr2line`

### 6.2 Board behavior quick reference

| Symptom | Cause |
|---------|-------|
| Net core SWD unreachable (JLink timeout / AP closed) | net core force-off; write `0x50005614=0` first, then connect |
| Net core halted by JLink does not resume | `g` before `qc` (or power-cycle FORCEOFF 1->0) |
| App core "gone" after west flash | the flash tail reset the app core / `--recover` erased it -> reflash the app core |
| Neither serial port outputs | JLink sessions suppress the CDC ports; exit JLink first, then re-open the port (and retrigger output) |
| Console dead after a power cycle: no banner, no `$ ` even for `help` (J-Link `halt` shows PC in `wait_reg_set` <- `clocks_shared_init`) | the LFXO never started: XL1/XL2 unrouted (see 6.1.2), so `EVENTS_LFCLKSTARTED` never came and the old unbounded wait parked the boot in front of the console. `lfxo_init()` routes the pins and the wait is bounded (~2 s), so the console comes up even with a dead crystal |
| J-Link connect prints `Device will be unsecured now` (InitTarget ~17 s) and afterwards **both cores' flash are blank** | the APPROTECT **soft branch** (CTRL-AP) re-arms on every hard reset (POR, RESET pin, and a FORCEOFF hold of the net core); the firmware must load it from UICR (`approtect_soft_load()` in `boards/nrf5340dk/system.c`, what Nordic's MDK SystemInit does). Without it a debugger attaching finds a locked port and "recovers" it with an erase-all -- and that erase-all, triggered from **either** core's CTRL-AP, wipes **both** cores. Not related to any NCS image. The **net core's** branch is opened only once its Zephyr image has booted: **never attach J-Link to `NRF5340_XXAA_NET` while the net core is force-off (right after power-up before `bt init` released it, or after any `FORCEOFF=1` write) -- observed twice on 2026-11-29, each time costing both images.** Diagnose the net core through the `build-hciipc-dbg` console (VCOM1) instead |
| Phone sees `eastra` only when lying on the board, every other scanner (PC adapter, Raspberry Pi 4) sees nothing while the console prints `advertising as 'eastra'` | the radio is off frequency: the 32 MHz crystal runs with its load capacitors off (see 6.4) |
| Console silent after a power cycle | most often the serial monitor still holding the stale handle from before the USB re-enumeration -- close and re-open the port; check with J-Link (safe now: `halt` + `regs`, PC in `wait_reg_set` means the LFCLK wait) before assuming firmware |

### 6.3 Dual-core memory contract (firmware on both sides must agree)

| Parameter | Value | Notes |
|-----------|-------|-------|
| Shared memory | `0x20070000`, 64 KB | top of app core RAM; the eastra linker script reserves it automatically with `CONFIG_BLUETOOTH` on |
| RPMsg buffers | 512 B x 64 | matches open-amp `RPMSG_BUFFER_SIZE` |
| vring layout | `status(4) \| RX bufs \| TX bufs \| vq[0]@tx_addr \| vq[1]@rx_addr` | both cores compute the same layout independently; note **vq[0] binds tx_addr, vq[1] binds rx_addr** (Zephyr `ipc_static_vrings.vq_setup`) |
| IPC channels | app->net kick = ch0; net->app kick = ch1 | from the DT mbox-names |

### 6.4 Advertisements nobody receives: the HFXO load capacitors

**Symptom**: the console shows the normal bring-up up to
`advertising as 'eastra'`, `bt info` says `advertising=1`, nRF
Connect on a phone lying on the board finds and even connects to the
device -- but a PC Bluetooth adapter or a Raspberry Pi 4 half a metre
away scans and never sees the address (two independent scanners
agreeing on "nothing" rules out the scanners).  The HCI side is
healthy; it is the carrier that is out of channel.

**Cause**: `OSCILLATORS.XOSC32MCAPS` (secure-only, `0x500045C4`)
holds the 32 MHz crystal's internal load capacitance, ENABLE bit 8.
Its reset value is 0 -- capacitors off, i.e. "external capacitors
fitted" -- and the DK fits none.  The bring-up in
`clocks_shared_init()` selects the crystal as HFCLK/HFCLK192M source
and starts it without touching the register, so the crystal runs
pulled high by the stray capacitance alone, far outside the ±150 kHz
a BLE receiver tolerates.  The SoftDevice Controller's radio is
driven from that crystal (HFCLK192M), so the whole of its output is
off frequency; only a strong, tolerant receiver at close range still
demodulates it.  Nothing else in the image writes the register: the
network core cannot (secure), and the stock NCS app core does it in
its own `soc/nordic/nrf53/soc.c`, which eastra does not run.

**Check** (J-Link Commander, app core AP):

```
device nrf5340_xxaa_app
connect
mem32 0x500045C4 1
```

`00000000` is the fault; after the fix the low 5 bits hold
CAPVALUE and bit 8 is set (`00000104` on the board tested).

**Fix** (in the tree): `hfxo_caps_init()` in
`boards/nrf5340dk/system.c` programs the register before
`TASKS_HFCLKSTART`, with the CAPVALUE the nRF5340 PS derives from the
FICR `XOSC32MTRIM` slope and offset for an 8 pF load -- the same
arithmetic as Zephyr's `soc/nordic/nrf53/soc.c`.  Verified by
writing the register at runtime over J-Link: the Raspberry Pi saw
the advertisements within the same scan.

---


| File | Responsibility |
|------|----------------|
| `subsys/ipc/ipc.c` | generic RPMsg static-vrings link layer (vrings / NS handshake / buffer pools / RX thread; releases the net core via `mailbox_release_peer()` once the shared memory is ready) |
| `subsys/bluetooth/nimble/transport/hci_rpmsg.c` | HCI glue: H4 framing + endpoint `nrf_bt_hci` + `ble_transport_*` (on the generic RPMsg subsystem) |
| `subsys/bluetooth/nimble/npl/npl_os_eas.c` | NimBLE NPL -> eastra kernel adaptation (eventq / callout / semaphores / critical sections) |
| `subsys/bluetooth/nimble/npl/include/syscfg/syscfg.h` | Kconfig -> `MYNEWT_VAL_*` bridge (`#include_next` over upstream defaults) |
| `subsys/bluetooth/nimble/bt_eas.c` | lifecycle: `nimble_port_init/run` |
| `boards/nrf5340dk/system.c` | shared clocks (LFXO on routed XL1/XL2 + 32M crystal with its load capacitors) + SPU EXTDOMAIN (net core prerequisites) |
| `samples/application/bleprph/gatt_svc.c` | the sample's GATT server: Nordic UART Service (RX echo to TX) + eastra demo service (read / write / notify / indicate), per-connection subscriptions |
| `drivers/mailbox/mailbox_nrf5340.c` | nRF5340 IPC doorbell driver (DT node `nordic,nrf-ipc`, implements the generic mailbox API) + `mailbox_release_peer()` releasing the net core |
| `samples/application/bleprph/` | Bluetooth peripheral sample (`bt` shell command, auto-advertising) |
| NCS: `zephyr/samples/bluetooth/hci_ipc` | the net core controller firmware |
