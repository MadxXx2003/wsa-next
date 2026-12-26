# Local Adafruit PN532 driver patch

This directory vendors Adafruit PN532 library v1.3.4 under its upstream license in `license.txt`.

Local changes:
- `inListPassiveTarget(uint16_t timeout = 500)` accepts a bounded response timeout instead of hard-coding 30 seconds.
- Removed unconditional diagnostic prints from the normal `inListPassiveTarget` path. The USB CDC port carries binary PN32 frames and must not receive text output.
- The helper continues reading the complete 64-byte packet buffer, allowing the application to parse optional ATS data after the NFCID.

The remaining Adafruit BusIO dependency is fetched by PlatformIO through `platformio.ini`.
