# LVGL Studio

A rich touch application for the ALIENTEK Explorer (STM32F407ZG,
800x480 TFT + GT9xxx capacitive touch).  It demonstrates the
application-sample shape: the directory overrides the board's weak
`main()` (see `include/eas/app.h`) and boots straight into the UI --
no shell command needed.

## Pages

Four pages, switched by the top button row:

### Dash

- Big 48 px clock face (HH:MM:SS) on the landing page; no
  battery-backed RTC, so it starts at 12:00:00 until SNTP moves it
- Date + weekday label in the header, recomputed from the epoch
- **Weather** card: temperature, a Chinese description, humidity
  and wind, fetched from the peer's `weather_proxy.py` (first
  fetch within ~10 s of boot, then every 15 min; `--.-` and
  `update failed` once fetches keep failing)
- **POT** arc gauge: the board potentiometer (RP1, PA5 / ADC1_IN5),
  read live by the worker thread every 100 ms
- **HEAP** arc gauge: free kernel heap, in KB and percent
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
- **Volume** slider: the ES8388 output gain, applied live while
  recording and playing.

### Controls

- **LED0 (PF9)** and **LED1 (PF10)** switches -- the two user
  LEDs, active low, wired straight through the GPIO API.
- **DAC1_OUT1 (PA4)** slider -- drives the DAC output from
  0 to 3300 mV; verify with a multimeter on the DAC pin.

### Sensors

- **HDG** ring: heading from the ST480MC magnetometer (soft-I2C),
  polled every 200 ms; reads `--` when the chip is absent.
- Accelerometer: X/Y/Z bars from the QMA6100P (soft-I2C), +-2 g
  full scale, polled every 200 ms.
- DHT11 cards: temperature and humidity from the data line on
  PG9, read every 4 s.  The DHT11 resolves whole degrees only, so
  the decimal stays `.0`; `--.-` when no sensor answers.

## SNTP clock sync + weather (peer auto-discovery)

The board has no battery-backed RTC: the clock starts at
12:00:00.  The worker discovers the direct-cable peer at runtime
and runs both SNTP and the weather fetch against it: the DHCP
lease's server id (or gateway) first -- a live peer by
construction, it just served us -- and, once the interface is up
without a lease (the static fallback address), the configured
`SAMPLE_LVGL_STUDIO_SNTP_FALLBACK`.  On a point-to-point link
that is exactly the PC (or Pi) on the other end.  When a later
exchange fails, discovery runs again on the next pass.

**Accuracy**: the display is anchored to the kernel tick
(`eas_tick_get()`), which is crystal-driven; SNTP just moves
the anchor.  Between syncs the clock stays exact -- it does not
count callbacks.

### PC-side peers

```powershell
python scripts/sntp_server.py 8123
python samples/application/lvgl_studio/weather_proxy.py
```

The SNTP port pairs with `CONFIG_SAMPLE_LVGL_STUDIO_SNTP_PORT`:
`prj.conf` ships 8123 for a Windows PC (its Time service owns
udp/123); for the Pi's chronyd set 123.  No DNS server is needed:
the weather GET targets the peer by IP literal, which resolves
without a query (`dns_server.py` only backs the `lookup` shell
command).  The board finds the peer on its own -- beyond running
the peers, only the SNTP port has to agree.

## Configuration

| Symbol | Kconfig default | Meaning |
|---|---|---|
| `SAMPLE_LVGL_STUDIO` | n | Gate the sample (self-enabled by prj.conf) |
| `SAMPLE_LVGL_STUDIO_LOG_LEVEL` | `LOG_DEFAULT_LEVEL` | Compile-time ceiling of the `studio` log module |
| `SAMPLE_LVGL_STUDIO_SNTP` | y | Enable SNTP sync |
| `SAMPLE_LVGL_STUDIO_SNTP_FALLBACK` | `192.168.10.1` | Peer address once the interface is up without a DHCP lease |
| `SAMPLE_LVGL_STUDIO_SNTP_PORT` | `123` (`8123` in prj.conf) | Peer's SNTP port (Windows PC: sntp_server.py; Pi chronyd: 123) |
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
- **Ethernet**: a direct cable from the board's RJ45 to the peer
  -- the lab Raspberry Pi's wired NIC or a Windows PC.  The board
  takes its address over DHCP and falls back to `192.168.10.10`
  when no server answers; the peer's NIC on the direct link
  should be `192.168.10.1` (`SAMPLE_LVGL_STUDIO_SNTP_FALLBACK`,
  adjust it if yours differs).
- **Third-party** (from the platform checkout, `eastra/`):
  `python scripts\external\repos.py ..\manifest.yaml fetch` to
  clone the pinned LVGL checkout into `third_party/lvgl/`.

### 2. Serve time from the Pi (one-time)

The lab Pi answers SNTP on the standard udp/123 through its
system chronyd -- no script to keep running:

```sh
sudo apt install -y chrony
echo 'allow 192.168.10.0/24' | sudo tee -a /etc/chrony/chrony.conf
sudo systemctl restart chrony
```

(A Windows-PC peer has no LAN NTP server: run sntp_server.py there
on an unprivileged port and point CONFIG_SAMPLE_LVGL_STUDIO_SNTP_PORT
at it -- prj.conf already ships 8123; for the Pi's chronyd use 123.)

### 3. Build and flash the board

```powershell
python build.py --app samples/application/lvgl_studio --stm32 --full --run --ext ..\manifest.yaml
```

`--run` flashes via OpenOCD and boots.  The serial console shows
the boot banner, then `eth: link up`, `net: eth0 up`, and about
5 seconds later `studio: clock synced via SNTP`.

### 4. Interact with the panel

- The **Dash** page is the landing page.  The time should show
  the local time (UTC + 8 by default) and the weather card fills
  in within ~15 s of boot.  Turn the blue potentiometer knob --
  the green POT arc follows.
- Tap **Recorder**: tap the red circle, speak into the mic, tap
  again to stop.  The VU bar dances while recording.  Tap PLAY
  to hear it from the speaker; the volume slider sets the gain.
- Tap **Controls**: toggle the two switches -- the user LEDs
  light.  Drag the slider -- the DAC pin voltage changes.
- Tap **Sensors**: tilt the board -- the X/Y/Z bars swing; the
  compass ring follows its heading.  The DHT11 cards read `--.-`
  until a sensor is wired to PG9.

### 5. (Optional) Shell commands

The serial shell (`$` prompt on COM8) still works alongside the
UI -- `help` lists the commands.  Try `test_kernel` while
watching the LOAD gauge climb.

## Verification checklist

| Step | Expected |
|---|---|
| Boot | Boot banner on serial; UI appears on the panel |
| Dash page | Time shows UTC + SNTP_TZ_HOURS after the sync; date + weekday match |
| Weather card | Temperature, description, humidity and wind appear within ~15 s of boot |
| POT gauge | Turn the potentiometer: arc follows live |
| LOAD gauge | Run `test_kernel` from the shell: LOAD jumps |
| Recorder | Tap REC, speak; VU bar dances.  Tap PLAY: recording plays |
| LED switches | Toggle: the physical LEDs light |
| DAC slider | Drag: multimeter on PA4 reads the set voltage |
| Sensors page | Tilt: X/Y/Z bars swing; without a DHT11 the cards read `--.-` |
| Serial log | `studio: clock synced via SNTP` after ~5 s, then `studio: weather ...` |

## Architecture

```
main.c              UI build (LVGL widgets) + worker thread + entry
  ├─ LVGL thread    lvgl_port_start() drives the display; a 100 ms
  │                 lv_timer paints shared state (clock, gauges, VU)
  ├─ studio worker  100 ms loop: ADC and sensor polling, peer
  │                 discovery, SNTP retry, weather fetch, audio
  │                 lifecycle; talks to the UI only through volatiles
  └─ audio ISRs     capture drain / playback refill in IRQ context

(subsys/net/lib      SNTP client: sntp_query(), one UDP query,
 net_sntp)           3 s timeout -- platform library, CONFIG_SNTP

weather.c           HTTP GET of the peer's weather proxy + JSON scan
                    (every 15 min, backing off while it fails)

scripts/sntp_server.py, samples/application/lvgl_studio/weather_proxy.py
                    fallback peers for a Windows-PC host (python)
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
   card root (the build artifact itself sits in the external root's
   `docs/fontgen/` next to its generator; copy it to the card).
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
   its eager RAM footprint.  Regenerate the bin from the external root's
   `docs/fontgen/` directory (one-time `npm install` there):

   ```
   cd <ext-root>/docs/fontgen && node gen_cn24_gb2312.js
   ```
