# IR Remote — transmit-only universal remote for retro-go / mariunder-one

Plays back IR codes from Flipper Zero `.ir` files (the [Flipper-IRDB](https://github.com/Lucaslhm/Flipper-IRDB)
format) using the board's SFH4346 IR LED on GPIO18. The board has **no IR
receiver**, so this transmits only — it does not learn/record remotes.

Uses the ESP32-S3 **RMT peripheral** (legacy ESP-IDF 4.4 driver) to generate the
38 kHz carrier and microsecond-accurate timing in hardware.

## Hardware

| Signal | Net | ESP32-S3 GPIO |
|--------|-----|---------------|
| IR TX  | SFH4346 anode | 18 (also `ADC2_CH7`, unused here) |

> If the LED is driven directly from the GPIO (no driver transistor), range is
> short — a few feet. A transistor + resistor is the usual fix for across-the-room
> range.

## Device selection

This app is registered with the `ir` extension, so the launcher's file browser
lists your `.ir` files directly — **that browser is the device picker**. Copy
Flipper-IRDB files onto the SD card under:

```
/sd/roms/irblaster/<brand or device>.ir
```

Pick one in the launcher to open it; the app lists its buttons. **Up/Down**
selects, **A** transmits, **Menu** exits.

## Supported `.ir` content

- **raw** buttons — sent verbatim (frequency + duty + timings from the file).
- **parsed** buttons — all of the Flipper parsed protocols are encoded here:
  `NEC`, `NECext`, `NEC42`, `NEC42ext`, `Samsung32`, `SIRC` / `SIRC15` /
  `SIRC20` (Sony), `Kaseikyo` (Panasonic family), `RC5`, `RC5X`, `RC6`, and
  `RCA`. The bit layouts, carriers and timings follow the Flipper Zero firmware,
  so Flipper-IRDB files replay identically. Any unrecognised protocol is listed
  but greyed out.

Carriers: 38 kHz for the NEC family, Samsung, Kaseikyo and RCA; 40 kHz for the
Sony SIRC family; 36 kHz for RC5/RC5X/RC6. Encoders live in
`components/irtx/ir_rmt.c` (`ir_encode`).

Limits: up to 64 buttons per file and a 4096-entry shared raw-timing pool;
over-long files are truncated.

## Build & flash

```
python rg_tool.py build irblaster --target mariunder-one
python rg_tool.py flash irblaster --target mariunder-one --port COMx
```

Registered in `rg_tool.py` (`PROJECT_APPS`) and the launcher
(`launcher/main/applications.c`).

## Layout

```
irblaster/
  CMakeLists.txt              top-level app project (COMPONENTS: main retro-go irtx)
  main/
    CMakeLists.txt
    main.c                    app entry + button menu UI
    irfile.c / irfile.h       Flipper .ir file parser
  components/irtx/
    CMakeLists.txt
    ir.h                      driver API + pin
    ir_rmt.c                  RMT carrier TX + all protocol encoders
```

## Notes / TODO

- Encoders are derived from the Flipper firmware's protocol definitions but have
  not yet been verified against real remotes on hardware.
- RC5/RC6 send a fixed toggle bit (0) per press; devices that require the toggle
  to flip between repeated presses may need it alternated.
- IR replay/transmit is for your own devices and authorized use only.
