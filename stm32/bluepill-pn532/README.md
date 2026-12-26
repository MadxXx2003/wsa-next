# Blue Pill + PN532 firmware

Initial milestone for the WSA-Next physical NFC reader backend.

## Target

- STM32F103C8T6 Blue Pill (64 KiB flash variant)
- PN532 breakout configured for **I²C**
- PlatformIO with the ST STM32 platform and Arduino framework

## Wiring

| PN532 | Blue Pill |
|---|---|
| SDA | PB7 |
| SCL | PB6 |
| IRQ | PB5 |
| GND | GND |
| VCC | Use the voltage supported by your breakout |

The firmware leaves the PN532 reset pin unused. The breakout must keep its reset input in its inactive state using its onboard circuit. If your board requires an external reset connection, we will add a configurable reset pin after identifying the exact breakout.

Check the breakout's I/O voltage and I²C pull-ups before connecting it. Do not assume every PN532 module is 5 V tolerant.

## Build and upload

From this directory:

```powershell
pio run
pio run -t upload --upload-port COM5
pio device monitor --port COM5 --baud 115200
```

Replace COM5 with the actual port. The first upload uses the STM32 ROM USART bootloader; the runtime connection is native USB CDC. If the board is already in the ROM bootloader, use BOOT0=1 and BOOT1/PB2=0, reset, upload, then return BOOT0 to 0 and reset to run the application.

The STM32F103C8 has a small flash budget. Check the linker size report before adding larger protocol or NFC stacks.

## Current milestone

- USB CDC binary transport
- PN32 frame header, sequence number, payload length, and CRC-16/CCITT-FALSE
- HELLO/CAPABILITIES and PING/PONG
- PN532 I²C initialization, firmware-version query, and SAM configuration
- Periodic retry if the PN532 is not detected

This is deliberately not the full NFC reader yet. Target polling, UID/ATQA/SAK/ATS reporting, ISO-DEP activation, and APDU exchange are the next milestones.

## Serial frame format

All multibyte fields are little-endian.

| Field | Size |
|---|---:|
| Magic `PN32` | 4 bytes |
| Protocol version | 1 byte |
| Message type | 1 byte |
| Sequence | 2 bytes |
| Payload length | 2 bytes |
| Payload | 0–256 bytes |
| CRC-16/CCITT-FALSE | 2 bytes |

CRC covers version through the end of the payload. Initial message types: HELLO=0x01, CAPABILITIES=0x02, PING=0x03, PONG=0x04, DEVICE_INFO=0x10, ERROR=0x7F.
