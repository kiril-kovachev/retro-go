# ScaryRF — sub-GHz (CC1101) app for retro-go / mariunder-one

A sub-GHz radio app for the mariunder-one board, inspired by
[ScaryRF-315-433mhz](https://github.com/FernandoHansen666/ScaryRF-315-433mhz)
(Arduino/ESP32, GPLv3). It boots as a normal retro-go app, brings up the CC1101
over SPI3, and implements OOK capture/replay, protocol decode, a band analyser,
an RSSI spectrum, a De Bruijn brute force, and Flipper-compatible `.sub` files.
Builds clean with ESP-IDF 4.4.1 for `RG_TARGET_MARIUNDER_ONE` (esp32s3).

## Hardware (from `mariunder-one.kicad_sch`)

The board (ESP32-S3) has a `Conn_02x04_C1101` header for a CC1101 module on its
**own SPI bus (SPI3)**, separate from the display/SD bus (SPI2):

| CC1101 | Net        | ESP32-S3 GPIO |
|--------|------------|---------------|
| SCK    | `SPI3_SCK` | 38 |
| MISO   | `SPI3_MISO`| 39 |
| MOSI   | `SPI3_MOSI`| 40 |
| CS     | `C1101_CS` | 8  |
| GDO0   | `C1101_GDO0` | 43 |
| GDO2   | `C1101_GDO2` | 44 |

These are the authoritative pin defines in
[`components/cc1101/cc1101.h`](components/cc1101/cc1101.h) (also documented in
`components/retro-go/targets/mariunder-one/config.h`).

> ⚠️ **GDO0/GDO2 (GPIO43/44) are the default UART0 console pins.** Make sure the
> console is routed over USB-Serial/JTAG (or leave GDO2 unused — the CC1101
> works with GDO0 alone) so serial logging and the RF interrupt don't clash.

## Features

Controls: D-pad navigates the menu, **Left/Right** change the carrier frequency
(315 / 433.92 / 868.3 / 915 MHz), **A** opens an item, **Menu** exits to the
launcher. WiFi is intentionally left off, so the ADC2 buttons (A/B/Select/Start)
stay usable.

- **CC1101 bring-up** on SPI3: soft reset, chip detection (PARTNUM/VERSION),
  register/strobe access, frequency programming and RSSI readout.
- **Receive / Replay** — async OOK/ASK capture via a GDO0 edge-timing ISR, with
  a PWM protocol decode (PT2262/EV1527 family) shown on screen; **A** replays
  the raw frame, **Select** saves it to the SD card.
- **Band Analyser** — RSSI sweep over 18 common sub-GHz bands (300–925 MHz),
  reporting the strongest and its level.
- **Spectrum** — ±2 MHz RSSI sweep around the tuned frequency, drawn as
  colour-coded bars; **Left/Right** re-tunes, **B** exits.
- **Brute Force** — De Bruijn B(2,12) sweep of all 12-bit OOK codes keyed out at
  350 µs/chip, behind a TX-warning confirm; **B** stops.
- **Load .sub** — reads a Flipper-format RAW `.sub` from `/sd/scaryrf/` and
  replays it; captures are saved in the same format.

The driver lives in [`components/cc1101`](components/cc1101); the higher-level
decode/analyser/spectrum/brute/`.sub` logic is in
[`main/subghz.c`](main/subghz.c).

### Not yet done / tuning needed

- **Not tested on hardware yet** — the above builds and links, but the RF
  behaviour has not been validated against a real radio.
- The OOK register profile in `cc1101_load_ook_config()`, the De Bruijn
  per-chip timing, and the spectrum dBm→bar scaling are sensible defaults that
  will likely want SmartRF-Studio / on-air tuning for a given module/antenna.
- `.sub` load/save uses a single fixed slot (`/sd/scaryrf/capture.sub`); there
  is no file browser yet.
- PWM decode covers the common short/long remotes; more protocols can be added
  in `subghz_decode()`.

## Build & flash

```
python rg_tool.py build scaryrf --target mariunder-one
python rg_tool.py flash scaryrf --target mariunder-one --port COMx
```

`scaryrf` is registered in `rg_tool.py` (`PROJECT_APPS`) and in the launcher
(`launcher/main/applications.c`). It is a ROM-less app, so the launcher shows a
single **Launch** entry under the "Sub-GHz (CC1101)" tab; open it to start.

## Layout

```
scaryrf/
  CMakeLists.txt            top-level app project (COMPONENTS: main retro-go cc1101)
  main/
    CMakeLists.txt
    main.c                  app entry + menu UI
    subghz.c / subghz.h     decode, analyser, spectrum, De Bruijn, .sub I/O
  components/cc1101/
    CMakeLists.txt
    cc1101.h                driver API + board pin map
    cc1101.c                SPI3 bring-up, reg access, freq, RSSI, OOK RX/TX
```

## Legal / licence

ScaryRF is GPLv3; retro-go ships a `COPYING`. Verify licence compatibility
before combining upstream ScaryRF code (a clean-room reimplementation of the RF
logic avoids the issue). Sub-GHz capture/replay/brute-force is for your own
devices and authorized testing only.
