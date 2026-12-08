# Android HIDL 1.2 module

This module builds a standalone Android 12L (API 32) arm64 HIDL NFC HAL and
packages it as a Magisk module. It does not build AOSP.

## Interface and service

- HIDL interface: `android.hardware.nfc@1.2::INfc`
- Instance: `default`
- Binary: `/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc`
- Init service: `nfc-pcsc`
- Device VINTF declaration: `/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml`

The module overlays a device-manifest fragment under `system/vendor/etc/vintf/manifest`.
Check the target ROM's existing device/ODM manifests before installation: a second
NFC HAL declaration or a stock service that also registers the default instance
must be resolved for that ROM. This module does not blindly remove a stock service.

## Build

- Compiler: Android NDK 27.3.13750724
- Platform headers and HIDL runtime libraries: Android 12L VNDK v31
- Frozen NFC HIDL 1.2 generated headers/interface libraries: VNDK v30 snapshots
  (the HIDL 1.2 interface is frozen; these are used only for the legacy NFC
  interface artifacts omitted from the v31 VNDK export)
- Target ABI/API: arm64-v8a / API 32
- Output: `android.hardware.nfc@1.2-service.pcsc`

Only this module is compiled; no full AOSP source tree is required.

## Transport

- Android connects to `127.0.0.1:37373`
- Windows forwards the port with `adb reverse tcp:37373 tcp:37373`
- Windows host talks to the physical PC/SC reader through `winscard.dll`

## Diagnostics and privacy

The HAL logs HIDL lifecycle calls, callback status/latency, NCI headers, bridge
connection state, and APDU sizes/status words. It deliberately does not log APDU
command or response contents.

## First-install smoke test

1. Install `nfc-pcsc-adb-magisk.zip` from the Android 12L HIDL 1.2 build artifact
   in Magisk, then reboot. Check the target ROM for an existing NFC HAL or
   conflicting VINTF declaration before enabling the module.
2. Download and extract the separate `nfc-pcsc-windows-host` artifact from the
   same GitHub Actions run. Start `nfc-pcsc-bridge.exe` in PowerShell. It should
   print that it is listening on `127.0.0.1:37373`.
3. In another PowerShell window, run:

   ```powershell
   adb reverse tcp:37373 tcp:37373
   adb reverse --list
   ```

4. Check that init started the service and hwservicemanager can see the HIDL
   instance:

   ```powershell
   adb shell getprop init.svc.nfc-pcsc
   adb shell lshal | findstr /I "android.hardware.nfc@1.2::INfc"
   ```

   The init property should be `running`; the HIDL listing should include the
   `default` instance.
5. Capture the HAL's lifecycle and transport diagnostics, then enable NFC and
   perform a normal card operation from the Android side:

   ```powershell
   adb logcat -v time -s android.hardware.nfc@1.2-service.pcsc
   ```

   The Windows console should report `Android HAL connected`. The HAL log should
   show `open`, `OPEN_CPLT`, reader-state updates, NCI traffic, and APDU lengths
   as the operation progresses. APDU contents are intentionally not logged.
6. If service startup or registration fails, collect:

   ```powershell
   adb logcat -b all -d | findstr /I "nfc-pcsc android.hardware.nfc hwservicemanager"
   adb logcat -b all -d | findstr /I "avc: denied"
   ```

   Keep the full HAL log and Windows bridge console output together when
   diagnosing a failure; timestamps let us correlate Binder lifecycle, reader
   state, and APDU exchange.
