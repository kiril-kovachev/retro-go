# ScaryRF — sub-GHz (CC1101) app for retro-go / mariunder-one

**Status: scaffold.** This is the skeleton of a sub-GHz radio app for the
mariunder-one board, inspired by
[ScaryRF-315-433mhz](https://github.com/FernandoHansen666/ScaryRF-315-433mhz)
(Arduino/ESP32, GPLv3). It boots as a normal retro-go app, brings up the CC1101
over SPI3, shows a menu, lets you choose the carrier frequency and watch the
live RSSI. The actual RF features are **not implemented yet** — they are stubbed
with TODOs.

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

## What works vs. what's TODO

Implemented (scaffold):
- CC1101 bring-up on SPI3, soft reset, chip detection (PARTNUM/VERSION).
- Register read/write, command strobes, status-register reads.
- Frequency programming (315 / 433.92 / 868.3 / 915 MHz) and RSSI readout.
- Menu UI on the 320×240 TFT via `rg_gui`; D-pad navigation; **Menu** exits to
  the launcher. WiFi is intentionally left off, so the ADC2 buttons stay usable.

TODO (the real work — see `cc1101.h` and `main/main.c`):
- Full async OOK/ASK modem register config.
- RX: GPIO ISR on GDO0, edge timestamping, RCSwitch-style decode + raw capture.
- TX: microsecond-accurate bit-bang replay (critical section, pinned core).
- Band analyser, RSSI spectrum, De Bruijn brute force.
- Flipper `.sub` load/save via `rg_storage`.

## Build & flash

```
IDF_TARGET=esp32s3 python rg_tool.py --target mariunder-one build scaryrf
IDF_TARGET=esp32s3 python rg_tool.py --target mariunder-one --port COMx flash scaryrf
```

`scaryrf` is registered in `rg_tool.py` (`PROJECT_APPS`) and in the launcher
(`launcher/main/applications.c`). It is a ROM-less app, so the launcher shows a
single **Launch** entry under the "Sub-GHz (CC1101)" tab; open it and pick Play.

> This scaffold has **not** been compiled with the ESP-IDF toolchain in this
> environment — expect to fix up minor build issues on the first `idf.py build`.

## Layout

```
scaryrf/
  CMakeLists.txt            top-level app project (COMPONENTS: main retro-go cc1101)
  main/
    CMakeLists.txt
    main.c                  app entry + menu UI
  components/cc1101/
    CMakeLists.txt
    cc1101.h                driver API + board pin map
    cc1101.c                SPI3 bring-up, reg access, freq, RSSI
```

## Legal / licence

ScaryRF is GPLv3; retro-go ships a `COPYING`. Verify licence compatibility
before combining upstream ScaryRF code (a clean-room reimplementation of the RF
logic avoids the issue). Sub-GHz capture/replay/brute-force is for your own
devices and authorized testing only.
