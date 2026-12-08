# Android HIDL 1.2 NFC PC/SC Magisk module

This module packages a standalone Android 12L (API 32) arm64 HIDL NFC HAL.
It does not build AOSP and does not require modifying the boot image.

## Device integration

- HIDL interface: `android.hardware.nfc@1.2::INfc`
- Instance: `default`
- Binary: `/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc`
- SELinux executable type: `hal_nfc_default_exec`
- SELinux process domain: `hal_nfc_default`
- HIDL server attribute: `hal_nfc_server`

The module adds the NFC hardware feature declaration at
`/system/product/etc/permissions/android.hardware.nfc.xml`.

## Startup

A normal Magisk module's `system/vendor/etc/init/nfc-pcsc.rc` is mounted
after init has parsed vendor init files. It therefore cannot be the only
startup mechanism. The module's `service.sh` runs in Magisk's late_start
phase, labels the mounted HAL executable as `hal_nfc_default_exec`, and
executes it. The module policy adds a process transition from the Magisk
service domain to the ROM's existing `hal_nfc_default` domain.

The init fragment is retained as a fallback for ROMs that arrange to load it
early. The service script checks the init service state and PID file to avoid
starting a duplicate daemon.

The target ROM must provide the SELinux types `hal_nfc_default`,
`hal_nfc_default_exec`, `hal_nfc_server`, `hal_nfc_hwservice`, and
`hidl_base_hwservice`. This module does not replace the ROM's NFC SELinux
policy or remove another NFC HAL.

## Build

- Compiler: Android NDK 27.3.13750724
- Platform headers and HIDL runtime libraries: Android 12L VNDK v31
- Frozen NFC HIDL 1.2 generated headers/interface libraries: VNDK v30 snapshots
- Target ABI/API: arm64-v8a / API 32
- Output: `nfc-pcsc-adb-magisk.zip`

Only this module is compiled; no full AOSP source tree is required.

## Transport

- Android connects to `127.0.0.1:37373`
- Windows forwards the port with `adb reverse tcp:37373 tcp:37373`
- Windows host talks to the physical PC/SC reader through `winscard.dll`

## Install and verify

1. Install the ZIP in Magisk and reboot.
2. Start the Windows `nfc-pcsc-bridge.exe`; it should listen on
   `127.0.0.1:37373`.
3. In PowerShell, run `.\adb reverse tcp:37373 tcp:37373`.
4. Check the service and registration:

   ```powershell
   .\adb shell getprop init.svc.nfc-pcsc
   .\adb shell ps -A -o PID,ARGS | Select-String -Pattern 'android.hardware.nfc@1.2-service.pcsc'
   .\adb shell lshal | Select-String -Pattern 'android.hardware.nfc@1.2::INfc'
   .\adb logcat -d -s NFC-PCSC android.hardware.nfc@1.2-service.pcsc
   ```

   The init property may be empty when the service was started by Magisk.
   The process listing should show the HAL, and `lshal` should show the
   `default` instance.

5. If startup fails, collect:

   ```powershell
   .\adb shell cat /data/adb/nfc-pcsc-hal.log
   .\adb logcat -b all -d | Select-String -Pattern 'NFC-PCSC|android.hardware.nfc|hwservicemanager|avc: denied'
   .\adb shell su -c "ls -Z /vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc"
   .\adb shell su -c "ps -AZ | grep android.hardware.nfc"
   ```

The HAL logs lifecycle calls, callback status/latency, NCI headers, bridge
connection state, and APDU sizes/status words. It deliberately does not log
APDU command or response contents.
