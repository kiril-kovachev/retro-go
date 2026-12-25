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
- **parsed** buttons — encoded here for: `NEC`, `NECext`, `Samsung32`, `SIRC`
  (Sony). Other protocols (`RC5`, `RC6`, `Kaseikyo`, …) are listed but greyed
  out until an encoder is added in `components/irtx/ir_rmt.c` (`ir_encode`).

Limits (scaffold): up to 64 buttons per file and a 4096-entry shared raw-timing
pool; over-long files are truncated.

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
    ir_rmt.c                  RMT carrier TX + NEC/NECext/Samsung32/SIRC encoders
```

## Notes / TODO

- Not tested on hardware yet.
- Add more protocol encoders (RC5/RC6/Kaseikyo) in `ir_encode()`.
- `NECext` encoding is a reasonable approximation; verify against real remotes.
- IR replay/transmit is for your own devices and authorized use only.
