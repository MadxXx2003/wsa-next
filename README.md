# NFC PC/SC over ADB

Standalone extraction of the NFC-A / ISO-DEP virtual controller from WSA-Next.

Android NFC framework -> AIDL INfc/default (frozen V1 API, Android 12+) -> virtual NCI 1.0 controller -> TCP 127.0.0.1:37373 -> adb reverse -> Windows loopback -> winscard.dll / PC/SC reader.

The Android HAL build targets Android 12L (API 32), arm64-v8a. It uses the frozen NFC AIDL V1 interface and Android NDK Binder NDK headers, rather than the Android 15 AIDL V2 interface. The CI build links against the NDK-provided `libbinder_ndk` stub and does not extract runtime libraries from a system image. The NCI controller and WSNF v1 framed APDU protocol are retained. Hyper-V sockets, WSA VM discovery, WSA init integration, and WSA-specific image injection are removed from this branch.

## Windows host
```powershell
cmake -S pc-host -B out/pc-host -A x64
cmake --build out/pc-host --config Release
.\out\pc-host\Release\nfc-pcsc-bridge.exe
```

## ADB transport
```powershell
adb reverse tcp:37373 tcp:37373
adb reverse --list
```
The Android HAL connects to 127.0.0.1:37373. ADB reverse carries the connection to the Windows host. Start the host before enabling NFC.

## First test
1. Build and run the Windows PC/SC bridge.
2. Run `adb reverse tcp:37373 tcp:37373`.
3. Install the device-specific HAL module only after resolving the stock NFC HAL conflict.
4. Enable NFC. Host should print `Android HAL connected`.
5. Insert a supported contact card; HAL should report ATR and announce the synthetic NFC-A ISO-DEP target.
6. Test with a harmless ISO-DEP SELECT/APDU test client before My e&.

PC/SC presence polling does not send APDUs. An APDU is transmitted only when Android's NFC stack requests an ISO-DEP data exchange. APDU contents are not logged.

## Magisk caveat
The Magisk layout is experimental. Android 12 supports both legacy HIDL and stable AIDL HALs, but the ROM's NFC framework lookup path and service policy must be confirmed before installation. The module is not considered flash-ready until service registration, VINTF placement, SELinux policy, and stock-service handling are validated on the target ROM.
