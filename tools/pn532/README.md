# PN532 Blue Pill serial monitor

This utility validates the USB CDC framing independently of the Windows NFC bridge.

## Install

```powershell
py -m pip install -r tools/pn532/requirements.txt
py tools/pn532/monitor.py --list
```

Close PlatformIO's serial monitor before opening the same COM port.

## Run

```powershell
py tools/pn532/monitor.py COM5
```

Expected output after the firmware starts and PN532 is wired/configured correctly:

- `RX CAPABILITIES`
- `RX DEVICE_INFO ... status=ready ... firmware=...`
- A `PONG` response every five seconds

A `DEVICE_INFO status=not-ready` or `ERROR` indicates that the serial transport works but the PN532 did not initialize. If no frames arrive, first check that the selected COM port is the Blue Pill's USB CDC port, that no other program has it open, and that the firmware actually enumerates as a USB serial device.

The monitor sends only HELLO and PING. It does not activate cards or exchange APDUs.
