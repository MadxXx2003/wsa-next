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


## Custom USB firmware updater (no Maple bootloader)

The optional `bluepill_f103c8_updater` + `bluepill_f103c8_usb_app` build produces a **single combined UART-flashable image**. The resident WSA updater is placed at `0x08000000`; the application is linked at `0x08005800`. It is a project-specific updater, not Maple and not the STM32 factory ROM bootloader.

Build both environments and merge them:

```powershell
pio run -e bluepill_f103c8_updater
pio run -e bluepill_f103c8_usb_app
py ..\\..\\tools\\pn532\\merge_firmware.py --bootloader .pio/build/bluepill_f103c8_updater/firmware.bin --application .pio/build/bluepill_f103c8_usb_app/firmware.bin --output .pio/build/firmware-usb-updater.bin
```

The regular NFC CI workflow publishes one ZIP artifact, `bluepill-pn532-firmware-package`, containing:
- `bluepill-first-flash-64k.bin`: combined updater + application + validity record for a 64 KiB MCU.
- `bluepill-first-flash-128k.bin`: the same layout with the validity record at the end of a 128 KiB MCU.
- `bluepill-usb-update.bin`: application-only image linked at `0x08005800`, for routine USB CDC updates.

For the one-time UART installation, read the actual flash capacity from the MCU flash-size register (do not infer it from Device ID `0x0410`). With the MCU in ROM bootloader mode, run:
```powershell
stm32flash.exe -r flash-size.bin -S 0x1FFFF7E0:2 COM5
[BitConverter]::ToUInt16([IO.File]::ReadAllBytes(".\\flash-size.bin"), 0)
```
The returned value is the flash capacity in KiB. Select the matching complete image and flash it at `0x08000000` with the ordinary STM32F1 ROM USART procedure (USB-to-UART adapter, BOOT0 high). For example, on a confirmed 64 KiB part:
```powershell
stm32flash.exe -w bluepill-first-flash-64k.bin -v -g 0x0 COM5
```
Then return BOOT0 low. Do not UART-flash `bluepill-usb-update.bin` at `0x08000000`; it is linked for `0x08005800`. The configured C8 target reserves 22 KiB for the updater and limits the application to 41 KiB and reserves the final 1 KiB page for a CRC-protected validity record. The merge script rejects either component if it exceeds its region.

Stop the normal `--pn532 COMx` bridge and any serial monitor before updating; the updater needs exclusive ownership of the COM port. After the command finishes and the board restarts, start the normal bridge again.

Routine update from Windows:

```powershell
nfc-pcsc-bridge.exe --update COM10 .pio/build/bluepill_f103c8_usb_app/firmware.bin
```

The file passed to `--update` is `bluepill-usb-update.bin` from the package, not either combined first-flash image. The bridge requests updater mode, transfers the image over native USB CDC in CRC-checked chunks, and waits for flash read-back verification. The updater never erases its own first 22 KiB. If a transfer is interrupted, rerun the command while the board remains in updater mode. The original UART ROM-bootloader recovery path remains available.

Power must remain connected during flashing. Before erasing the application, the updater invalidates its validity record in the final flash page. It writes a new record only after the complete application passes CRC and vector-table checks. If power is lost mid-update, the resident updater remains intact and stays in update mode rather than jumping into a partial image. The updater reads the physical flash capacity register and locates the validity record at the end of detected flash. The first-flash ZIP includes 64 KiB and 128 KiB variants; select the correct one before programming.
