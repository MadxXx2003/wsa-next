# NFC PC/SC over ADB

Standalone extraction of the NFC-A / ISO-DEP virtual controller from WSA-Next.

Android NFC framework -> HIDL `android.hardware.nfc@1.2::INfc/default` -> virtual NCI 1.0 controller -> abstract Unix socket `nfc-pcsc` -> ADB reverse -> Windows loopback TCP `127.0.0.1:37373` -> `winscard.dll` / PC/SC reader.

The Android HAL build targets Android 12L (API 32), arm64-v8a. It uses the frozen NFC HIDL 1.2 interface artifacts and Android 12L VNDK libraries. CI builds only the standalone HAL and Windows PC/SC bridge; it does not require a full Android source tree.

## Windows host

```powershell
cmake -S pc-host -B out/pc-host -A x64
cmake --build out/pc-host --config Release
.\\out/pc-host/Release/nfc-pcsc-bridge.exe
```

## Android installation

The Magisk module cannot provide the init service declaration through a late
`system/vendor/etc/init` overlay: init has already parsed vendor init files
by the time Magisk mounts ordinary modules. The HAL must be installed into
the real writable `/vendor` view before reboot.

GitHub Actions publishes:
- `nfc-pcsc-adb-magisk.zip`: supplemental SELinux policy and NFC feature declaration only
- `nfc-pcsc-vendor-installer.zip`: PowerShell installer plus HAL, init RC and VINTF payload

Install the Magisk module first, then extract the vendor installer and run
`install-vendor-hal.ps1`. On an existing installation, its first run removes
the old late-start launcher and Magisk vendor overlays and asks for one reboot.
Run it again after that reboot to install the files using `adb remount`; then
reboot once more. Full steps and verification commands are in
[`magisk/INSTALL-NOTES.md`](magisk/INSTALL-NOTES.md).

The installer requires `adb root` and persistent `adb remount` support. If
the target cannot provide a writable vendor overlay, its vendor image must be
patched and repacked offline instead. Do not force-write a read-only partition.

## ADB transport

After the HAL is confirmed running and registered:

```powershell
.\\adb reverse localabstract:nfc-pcsc tcp:37373
.\\adb reverse --list
```

The Android HAL connects to the abstract Unix socket `nfc-pcsc`; ADB forwards
that connection to the Windows listener at `127.0.0.1:37373`. Start the Windows
host before enabling NFC.

## Dual-target discovery experiment (opt-in)

Normal operation remains single-target. To enable the two-endpoint diagnostic
batch for one NFC discovery cycle onward, run from the Windows platform-tools
directory:

```powershell
.\adb root
.\adb shell setprop persist.vendor.nfc.pcsc.dual_target 1
.\adb shell getprop persist.vendor.nfc.pcsc.dual_target
```

Toggle NFC off/on (or restart the NFC service) so the HAL receives a new
`RF_DISCOVER_CMD`. The HAL then announces two distinct NFC-A ISO-DEP entries:
discovery ID 1 is a synthetic decoy and discovery ID 2 is the PC/SC-backed
endpoint. Android's multi-discovery handling should activate ID 1, put it to
Sleep, and then select ID 2. APDUs received on ID 1 are isolated from the
physical reader; ID 2 is the only endpoint forwarded to PC/SC.

Disable the experiment and return to the original single-target path with:

```powershell
.\adb shell setprop persist.vendor.nfc.pcsc.dual_target 0
.\adb shell getprop persist.vendor.nfc.pcsc.dual_target
```

The property is sampled at the start of each RF discovery cycle. Check HAL logs
for `Announced dual-target ISO-DEP discovery batch`, then selection IDs 1 and
2, and a Sleep deactivation for ID 1 before ID 2 is selected. A successful CI
build proves compilation and packet tests, not that WSA's runtime framework
actually performs this sequence; runtime log confirmation is still required.

## Test order

1. Confirm `init.svc.nfc-pcsc=running`
2. Confirm `android.hardware.nfc@1.2::INfc/default` appears in `lshal`.
3. Start the Windows bridge and configure `adb reverse`.
4. Confirm the host reports an Android HAL connection.
5. Only then run the existing NFC protocol tests and harmless ISO-DEP APDU tests.

PC/SC presence polling does not send APDUs. APDUs are transmitted only when
Android's NFC stack requests an ISO-DEP data exchange. APDU contents are not
logged.
