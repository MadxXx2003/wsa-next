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
