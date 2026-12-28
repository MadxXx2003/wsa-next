# PN532 Blue Pill serial monitor

This utility validates the USB CDC framing independently of the Windows NFC bridge.

## Install

```powershell
py -m pip install -r tools/pn532/requirements.txt
py tools/pn532/monitor.py --list
```

Close PlatformIO's serial monitor before opening the same COM port.

## Run the passive monitor

```powershell
py tools/pn532/monitor.py COM5
```

Expected output after the firmware starts and PN532 is wired/configured correctly:

- `RX CAPABILITIES`
- `RX DEVICE_INFO ... status=ready ... firmware=...`
- A `PONG` response every five seconds

A `DEVICE_INFO status=not-ready` or `ERROR` indicates that the serial transport works but the PN532 did not initialize. If no frames arrive, first check that the selected COM port is the Blue Pill's USB CDC port, that no other program has it open, and that the firmware actually enumerates as a USB serial device.

The monitor sends only HELLO and PING. It does not activate cards or exchange APDUs.

## Target lifecycle diagnostic

To reproduce the PN532 target deactivation/reselection sequence used by the NFC HAL, see
[ TARGET_LIFECYCLE_TEST.md ](TARGET_LIFECYCLE_TEST.md) and run:

```powershell
py -m pip install pyserial
py tools/pn532/target_lifecycle_test.py COM10
```

This test waits for a physical NFC-A card, then performs InDeselect, InSelect,
and a second InDeselect. It does not send APDUs or write to the card. Close the
Windows NFC bridge and all other serial-port users before running it.
