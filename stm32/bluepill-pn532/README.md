# Blue Pill + PN532 firmware

STM32duino firmware for the WSA-Next physical NFC-A reader backend.

## Target

- STM32F103C8T6 Blue Pill (64 KiB flash variant)
- PN532 breakout configured for **I²C**
- PlatformIO with the ST STM32 platform and Arduino framework

## Wiring

| PN532 | Blue Pill |
|---|---|
| SDA | PB7 |
| SCL | PB6 |
| IRQ | PB5 (optional; I²C mode polls the PN532 RDY status byte instead) |
| GND | GND |
| VCC | Use the voltage supported by your breakout |

The PN532 reset input is not wired. PB0 is used only as an unconnected dummy GPIO because Adafruit_PN532 calls pinMode() on its reset argument unconditionally. IRQ on PB5 is optional in I²C mode; the library checks the PN532 I²C RDY status byte. Check the breakout's I/O voltage and I²C pull-ups before connecting it. Do not assume every PN532 module is 5 V tolerant.

## Build and upload

From this directory:

```powershell
pio run
pio run -t upload --upload-port COM5
```

Replace COM5 with the actual port. The first upload uses the STM32 ROM USART bootloader; runtime communication uses native USB CDC. For ROM bootloader upload, use BOOT0=1 and BOOT1/PB2=0, reset, upload, then return BOOT0 to 0 and reset to run the application.

## Current functionality

- USB CDC binary transport (no text logging on the data port)
- PN32 frame header, sequence number, payload length, and CRC-16/CCITT-FALSE
- HELLO/CAPABILITIES and PING/PONG
- PN532 I²C initialization, firmware-version query, SAM configuration
- Repeated NFC-A passive polling (500 ms response window) with target insertion/removal debounce
- Actual 4-, 7-, or 10-byte UID, SENS_RES (ATQA), SEL_RES (SAK), and ATS response parameters (when returned by PN532) extracted from the full InListPassiveTarget response
- Short ISO-DEP APDU exchange using PN532 InDataExchange (Adafruit library buffer currently limits command APDUs to 62 bytes)
- Automatic PN532 re-probe if initialization fails

The firmware reports NFC-A target metadata including ATS when the PN532 returns it, and accepts short ISO-DEP APDU requests. Health probes and RF polling use the same cadence as the standalone hardware diagnostic (3-second firmware probe; 700-ms poll start interval) so production exercises the same stable PN532 command sequence. The vendored Adafruit driver bounds APDU response copies to its 64-byte packet buffer. Long APDUs/chaining remain follow-up work.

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

CRC covers version through the end of the payload.

| Type | Value | Payload |
|---|---:|---|
| HELLO | 0x01 | empty |
| CAPABILITIES | 0x02 | protocol version, board ID, feature bitmap (LE) |
| PING | 0x03 | arbitrary echo payload |
| PONG | 0x04 | same payload as PING |
| DEVICE_INFO | 0x10 | status, chip, firmware major, minor, support flags |
| TARGET_PRESENT | 0x20 | UID length, UID, ATQA[0], ATQA[1], SAK |
| TARGET_LOST | 0x21 | empty |
| APDU_REQUEST | 0x30 | raw short C-APDU (4–62 bytes) |
| APDU_RESPONSE | 0x31 | status byte (0=success), then R-APDU bytes |
| ERROR | 0x7F | error code |

TARGET_PRESENT is emitted only when a new target or changed target metadata is detected. TARGET_LOST is emitted after three consecutive unsuccessful polls to debounce brief RF misses.

## Diagnostic monitor

From the repository root:

```powershell
py -m pip install -r tools/pn532/requirements.txt
py tools/pn532/monitor.py --list
py tools/pn532/monitor.py COM10
```

Place the card over the PN532 antenna coil, not the Blue Pill MCU. The monitor should print TARGET_PRESENT with the card's UID, ATQA and SAK, then TARGET_LOST when it is removed.
