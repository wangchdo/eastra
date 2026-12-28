# LVGL Studio

A rich touch application for the ALIENTEK Explorer (STM32F407ZG,
800x480 TFT + GT9xxx capacitive touch).  It demonstrates the
application-sample shape: the directory overrides the board's weak
`main()` (see `include/eas/app.h`) and boots straight into the UI --
no shell command needed.

## Pages

Three pages, switched by the top button row:

### Clock

- Big 48 px clock face (HH:MM:SS) with a seconds progress ring
- Date + weekday label, recomputed from the epoch
- **POT** arc gauge: the board potentiometer (RP1, PA5 / ADC1_IN5),
  read live by the worker thread every 100 ms
- **LOAD** arc gauge: real CPU load from `eas_cpu_load_pct()`
  (kernel tick accounting, see `kernel/sched.c`)
- **NTP** status label in the header: shows sync state and server

### Recorder

- Red circular **REC** button: tap to start recording from the
  on-board electret mic (ES8388 codec, I2S2ext capture path),
  tap again to stop.  Up to 5 s at 16 kHz mono (160 KB in the
  external FSMC SRAM, `.ext_ram` section).
- Live **VU level bar**: each capture DMA drain ISR publishes the
  buffer peak; the UI paints it with a smooth decay.
- **PLAY** button: echoes the recording out of the speaker
  (audio playback reuses the same card, mono duplicated to L/R).

### Controls

- **LED0 (PF9)** and **LED1 (PF10)** switches -- the two user
  LEDs, active low, wired straight through the GPIO API.
- **DAC1_OUT1 (PA4)** slider -- drives the DAC output from
  0 to 3300 mV; verify with a multimeter on the DAC pin.

## SNTP clock sync + weather (peer auto-discovery)

The board has no battery-backed RTC: the clock starts at
12:00:00.  Neither the SNTP server nor the weather proxy address
is configured anywhere -- the worker discovers the direct-cable
peer at runtime: it pings across the local subnet (.1 first,
one address per 100 ms) and latches the first responder, which
on a point-to-point link is exactly the PC (or Pi) on the other
end.  When a later exchange fails, the sweep restarts.

**Accuracy**: the display is anchored to the kernel tick
(`eas_tick_get()`), which is crystal-driven; SNTP just moves
the anchor.  Between syncs the clock stays exact -- it does not
count callbacks.

### PC-side peers

```powershell
python scripts/sntp_server.py 8123
python samples/application/lvgl_studio/weather_proxy.py
python scripts/dns_server.py
```

The SNTP port pairs with `CONFIG_SAMPLE_LVGL_STUDIO_SNTP_PORT`
(8123: the Windows Time service owns udp/123; on the Pi, chronyd
serves the standard 123 instead).  dns_server.py is a transparent
forwarder on udp/15353 (the standard 53 is held unusable by the
Windows ICS service), pairing with `CONFIG_DNS_PORT`.  The board
finds the peer and all services on its own -- nothing is
configured on either side beyond running them.

## Configuration

| Symbol | Default | Meaning |
|---|---|---|
| `SAMPLE_LVGL_STUDIO` | n | Gate the sample (self-enabled by prj.conf) |
| `SAMPLE_LVGL_STUDIO_SNTP` | y | Enable SNTP sync |
| `SAMPLE_LVGL_STUDIO_SNTP_PORT` | `8123` | Peer's SNTP port (Windows PC: sntp_server.py; Pi chronyd: 123) |
| `SAMPLE_LVGL_STUDIO_SNTP_TZ_HOURS` | `8` | UTC to local offset |

## Build and flash

Needs `-DMANIFEST` for the LVGL third-party checkout.

```powershell
# From the platform checkout (eastra/):
python build.py --app samples/application/lvgl_studio --stm32 --full --ext ..\manifest.yaml

# Or as a module on top of a platform build:
cmake -B build/stm32 -DBOARD=stm32f407zg-explorer ^
      -DMODULES=samples/application/lvgl_studio ^
      -DMANIFEST=..\manifest.yaml -GNinja
cmake --build build/stm32
cmake --build build/stm32 --target flash
```

## Running the application

### 1. Prerequisites

- **Hardware**: ALIENTEK Explorer STM32F407ZG, powered via USB.
- **ST-Link**: USB cable to the on-board ST-Link (SWD).
- **Serial**: the on-board CH340 USB-serial on **COM8** @ 115200
  8N1 (for boot logs and `studio: clock synced` diagnostics).
- **Ethernet**: a direct cable from the board's RJ45 to the lab
  Raspberry Pi's wired NIC.  The board is `192.168.10.10`; the
  Pi's NIC on the direct link should be `192.168.10.1` (adjust
  the Kconfig if yours differs).
- **Third-party**: `python ..\scripts\external\repos.py ..\manifest.yaml fetch`
  to clone the pinned LVGL checkout into `third_party/lvgl/`.

### 2. Serve time from the Pi (one-time)

The lab Pi answers SNTP on the standard udp/123 through its
system chronyd -- no script to keep running:

```sh
sudo apt install -y chrony
echo 'allow 192.168.10.0/24' | sudo tee -a /etc/chrony/chrony.conf
sudo systemctl restart chrony
```

(A Windows-PC peer has no LAN NTP server: run sntp_server.py there
on an unprivileged port, e.g. 8123, and pair it with
CONFIG_SAMPLE_LVGL_STUDIO_SNTP_PORT.)

### 3. Build and flash the board

```powershell
python build.py --app samples/application/lvgl_studio --stm32 --full --run --ext ..\manifest.yaml
```

`--run` flashes via OpenOCD and boots.  The serial console shows
the boot banner, then `eth: link up`, `net: eth0 up`, and about
5 seconds later `studio: clock synced via SNTP`.

### 4. Interact with the panel

- The **Clock** page is the landing page.  The time should show
  the Pi's local time (UTC + 8 by default).  Turn the blue
  potentiometer knob -- the green POT arc follows.
- Tap **Recorder**: tap the red circle, speak into the mic, tap
  again to stop.  The VU bar dances while recording.  Tap PLAY
  to hear it from the speaker.
- Tap **Controls**: toggle the two switches -- the user LEDs
  light.  Drag the slider -- the DAC pin voltage changes.

### 5. (Optional) Shell commands

The serial shell (`$` prompt on COM8) still works alongside the
UI -- `help` lists the commands.  Try `test_kernel` while
watching the LOAD gauge climb.

## Verification checklist

| Step | Expected |
|---|---|
| Boot | Boot banner on serial; UI appears on the panel |
| Clock page | Time shows PC time after SNTP sync; seconds ring rotates |
| POT gauge | Turn the potentiometer: arc follows live |
| LOAD gauge | Run `test_kernel` from the shell: LOAD jumps |
| Recorder | Tap REC, speak; VU bar dances.  Tap PLAY: recording plays |
| LED switches | Toggle: the physical LEDs light |
| DAC slider | Drag: multimeter on PA4 reads the set voltage |
| Serial log | `studio: clock synced via SNTP` after ~5 s |

## Architecture

```
main.c              UI build (LVGL widgets) + worker thread + entry
  ├─ LVGL thread    lvgl_port_start() drives the display; a 100 ms
  │                 lv_timer paints shared state (clock, gauges, VU)
  ├─ studio worker  100 ms loop: ADC sample, SNTP retry, audio
  │                 lifecycle; talks to the UI only through volatiles
  └─ audio ISRs     capture drain / playback refill in IRQ context

(subsys/net/lib      SNTP client: sntp_query(), one UDP query,
 net_sntp)           3 s timeout -- platform library, CONFIG_SNTP
scripts/*_server.py fallback peers for a Windows-PC host (python)
```

Thread-safety by design: the worker and ISRs write small volatile
fields; only the LVGL timer reads them (single reader); UI events
set request flags consumed by the worker.

## Chinese text on the LCD (two-tier fonts)

The weather description renders in Chinese (`studio_weather_desc()`
returns UTF-8).  Two fonts cooperate:

1. **wx_cn_24.c** -- a compiled-in Noto Sans SC 24 px subset (ASCII +
   the ~12 glyphs the descriptions use), generated from the OFL
   font (SIL Open Font License 1.1 -- bitmap subsets may be
   redistributed; obtain the font e.g. via
   `npm pack @expo-google-fonts/noto-sans-sc`):

   ```
   npx lv_font_conv --font NotoSansSC-Regular.ttf --size 24 --bpp 2 \
       --format lvgl --no-compress \
       --range 0x20-0x7E,0x6674,0x591A,0x4E91,0x9634,0x96FE,0x6BDB,0x96E8,0x96EA,0x9635,0x96F7,0x672A,0x77E5 \
       --lv-font-name wx_cn_24 -o wx_cn_24.c
   ```

   It is the fallback when no card/font bin is present (the file is
   generated: it carries a `clang-format off` guard -- re-add it
   after regenerating).

2. **cn24.bin** -- the GB2312 hanzi library (24 px, 2 bpp) (zones 16..87, 6763
   glyphs + ASCII + CJK punctuation, ~945 KB) living on the SD
   card root (the build artifact itself sits in the assembly's
   `fontgen/` next to its generator; copy it to the card).
   `studio_ui()` paints the UI first, then loads it
   through `eas_lvgl_font_load_fatfs()` (subsys/lvgl/font_file.c):
   an lv_fs 'S' driver over FatFs + upstream's binfont loader with
   dynamic_glyph_load, so only the metadata (~123 KB: loca + glyph
   descriptors + cmap) enters the external-SRAM LVGL heap
   (CONFIG_LVGL_HEAP_SIZE=576 KiB) while every glyph bitmap is
   read from the card on demand.  The HZK-in-external-flash
   pattern, modernized: Unicode, no GBK, no dedicated font FLASH.

   The eager glyph-descriptor scan walks the whole glyf table
   (the bit-iterator's cache window jumps over bitmaps), so the
   load costs ~0.9 MB of card traffic -- about 3 s on the
   bit-bang SPI host (see drivers/sd/sd_spi.c fast path).  The
   full U+4E00..U+9FA5 block (~2.7 MB) also works; it multiplies
   that window by three.

   `scripts/parse_binfont.py` (host) validates a bin and prints
   its eager RAM footprint.  Regenerate the bin from the assembly's
   `fontgen/` directory (one-time `npm install` there):

   ```
   cd <ext-root>/fontgen && node gen_cn24_gb2312.js
   ```
