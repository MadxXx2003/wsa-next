# PN532 Blue Pill target lifecycle test

## Install

```powershell
py -m pip install pyserial
```

## Before running

1. Connect the Blue Pill and identify its USB CDC port (currently COM10).
2. Close `nfc-pcsc-bridge.exe`, PlatformIO Serial Monitor, the old monitor script,
   and every other program that may have the port open.
3. Keep the NFC card away from the reader until the script asks you to present it.

## Run from the repository root

```powershell
py tools/pn532/target_lifecycle_test.py COM10
```

For a full PN32 frame trace:

```powershell
py tools/pn532/target_lifecycle_test.py COM10 --verbose
```

The default detection window is 120 seconds; change it with `--wait 180`.

## Test sequence

1. Send PN32 v2 HELLO and validate CAPABILITIES and DEVICE_INFO.
2. Enable one generic NFC-A discovery entry: poll type `0x00`, frequency 1,
   500 ms period.
3. Wait for TARGET_PRESENT inventory v3; print the raw record and decode
   ATQA, SAK, UID, and ATS when the firmware record contains them.
4. Stop discovery.
5. Test `InDeselect(Tg)` (operation 1, NCI Sleep).
6. Test `InSelect(Tg)` (operation 4, reselect).
7. If reselect succeeds, test `InDeselect(Tg)` a second time.
8. Clean up with `InRelease(Tg=0)` (operation 0, release all).

The script sends no APDUs and does not write card data. A failure code with bit
7 set is the firmware's encoded PN532 status; for example, `0xA7` represents
raw PN532 status `0x27`.

## Interpreting results

- All three operations succeed: isolated target lifecycle works; compare
  Android's timing and command order.
- First deselect fails but reselect succeeds: target context is still
  addressable; focus on InDeselect handling/state semantics.
- Both first deselect and reselect fail: investigate AutoPoll initialization
  and whether its Tg remains addressable.
- Deselect succeeds but reselect fails: investigate retained-target/InSelect.
- First deselect and reselect succeed but second deselect fails: investigate
  the post-reselection state transition.

## Protocol limitation

The current PN32 v2 firmware has no command for `InListPassiveTarget`.
This script tests the existing InAutoPoll path only; it cannot compare AutoPoll
against InListPassiveTarget until that command is added to the firmware protocol.
