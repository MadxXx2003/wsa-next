# PN532 Windows host backend

The Windows bridge can use either its original PC/SC reader backend or the Blue Pill PN532 serial backend.

## Run with PN532

Close the Python monitor first (only one process can own COM10), then start:

```powershell
nfc-pcsc-bridge.exe --pn532 COM10
```

The bridge opens the Blue Pill USB CDC port at 115200 baud, performs the PN32 HELLO handshake, and continues using the existing WSNF socket protocol toward Android. Keep the existing ADB reverse mapping:

```powershell
./adb reverse localabstract:nfc-pcsc tcp:37373
```

Without `--pn532 COMx`, the bridge retains its PC/SC behavior.

## Current PN532 path

- Native NFC-A UID, ATQA and SAK are forwarded to the Android HAL.
- Android NCI discovery/activation uses those physical values rather than the old fixed synthetic UID/ATQA/SAK.
- NCI DATA APDUs are sent to the Blue Pill and exchanged with PN532 `InDataExchange`.
- Current Adafruit PN532 library buffer limits one command APDU to 62 bytes. The HAL advertises that limit.
- ATS response parameters are forwarded when the PN532 includes them in InListPassiveTarget. The HAL does not substitute PC/SC ATR historical bytes or invent an ATS for native PN532 cards.
- Extended/large APDU chaining and full ATS extraction remain follow-up work.

The `tools/pn532/monitor.py` diagnostic tool and the bridge must not be open on the COM port at the same time.
