# PN532 Windows host backend

The Windows bridge can use either its original PC/SC reader backend or the Blue Pill PN532 serial backend.

## Run with PN532

Close the Python monitor first (only one process can own COM10), then start:

```powershell
nfc-pcsc-bridge.exe --pn532 COM10
```

If ADB is not on `PATH`, provide its executable explicitly:

```powershell
nfc-pcsc-bridge.exe --pn532 COM10 --adb .\\platform-tools\\adb.exe
```

Use `--serial DEVICE_ID` if more than one Android device is attached. The bridge opens the Blue Pill USB CDC port at 115200 baud, performs the PN532 HELLO handshake, and supervises ADB root availability, `adb reverse localabstract:nfc-pcsc tcp:37373`, and Android NFC service startup/recovery. A separate manual `adb reverse` command is no longer required. Keep the diagnostic monitor closed while the bridge owns COM10.

Without `--pn532 COMx`, the bridge retains its PC/SC reader backend.

## Current PN532 path

- Native NFC-A UID, ATQA and SAK are forwarded to the Android HAL.
- Android NCI discovery/activation uses those physical values rather than the old fixed synthetic UID/ATQA/SAK.
- NCI DATA APDUs are sent to the Blue Pill and exchanged with PN532 `InDataExchange`.
- Current Adafruit PN532 library buffer limits one command APDU to 62 bytes. The HAL advertises that limit.
- ATS response parameters are forwarded when the PN532 includes them in InListPassiveTarget. The HAL does not substitute PC/SC ATR historical bytes or invent an ATS for native PN532 cards.
- Extended/large APDU chaining and full ATS extraction remain follow-up work.

The `tools/pn532/monitor.py` diagnostic tool and the bridge must not be open on the COM port at the same time.

- PN532 `InAutoPoll` stops after the first matching technology returns target(s); the current single-command scan therefore cannot guarantee exhaustive cross-technology inventory if an earlier technology already has a target. This is an NXP controller limitation, not an NFC-A/MIFARE filter in the HAL. A multi-pass scan that preserves/reselects target contexts is still outstanding.
- NFC-DEP/LLCP and Listen Mode are deliberately not advertised as supported until their complete NCI activation, data, and lifecycle paths exist.

- A physical tag exposing multiple RF protocols is not yet enumerated as multiple NCI discovery entries sharing one discovery ID; AOSP's Sleep/next-select path is implemented, but multi-protocol inventory still needs a multi-pass PN532 design.
