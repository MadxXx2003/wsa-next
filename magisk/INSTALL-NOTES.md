# Device-specific installation requirement

This build targets the Android 12/12L NFC AIDL V1 interface on arm64. Android 12 also supports legacy NFC HIDL interfaces; the presence of system HIDL libraries alone does not establish which interface the ROM's NFC framework will select.

The Magisk service registration, VINTF declaration placement, SELinux domain/policy, and any stock-service handling are device-specific. Do not flash this experimental module until those are validated on the target ROM.

The HAL binary uses the AIDL instance `android.hardware.nfc.INfc/default` and the Android 12 frozen V1 interface.

## Build target
- Android platform: API 32 (Android 12L)
- NFC AIDL interface: frozen V1
- ABI: arm64-v8a
- NDK: 27.3.13750724

## Transport
- Android connects to `127.0.0.1:37373`
- Windows forwards the port with `adb reverse tcp:37373 tcp:37373`
- Windows host talks to the physical PC/SC reader through `winscard.dll`
