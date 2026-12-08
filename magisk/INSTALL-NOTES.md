# Android HIDL 1.2 NFC PC/SC installation

This branch builds a standalone Android 12L (API 32) arm64 HIDL NFC HAL.
It does not build AOSP. The HAL implementation, NCI transport, and protocol
tests are unchanged by this installation-flow update.

## Why the install is split

A Magisk module's `system/vendor/etc/init/*.rc` overlay is mounted too late
for Android init's normal vendor-init parsing. A Magisk `service.sh` is also
not an init service: it launches a detached process late in boot, outside
init's service supervision and without an `init.svc.*` state property.

The HAL executable, init service declaration, and VINTF manifest must instead
be present in the real writable `/vendor` view before the next boot's init
parses `/vendor/etc/init`.

The Magisk module is now policy/feature-only. It retains `sepolicy.rule` and
the NFC hardware feature declaration; it no longer packages the vendor binary,
vendor init fragment, VINTF manifest, or a late-start launcher.

## Build artifacts

The GitHub Actions artifact contains:

- `nfc-pcsc-vendor-installer.zip`: host-side PowerShell installer and vendor payload
- `nfc-pcsc-adb-magisk.zip`: policy-only Magisk module
- `android.hardware.nfc@1.2-service.pcsc`: standalone HAL binary
- `pcsc-socket-probe`: standalone AF_UNIX transport probe

## Install

1. Install `nfc-pcsc-adb-magisk.zip` in Magisk. Do not reboot yet.
   This retains the supplemental SELinux policy and NFC feature declaration.
2. Extract `nfc-pcsc-vendor-installer.zip` on Windows.
3. Open PowerShell in the extracted directory (or the platform-tools directory
   and provide the installer path). Connect the target over ADB.
4. Run:

   ```powershell
   .\\install-vendor-hal.ps1 -Adb "F:\\hack\\new\\platform-tools\\adb"
   ```

   The first run on an existing installation removes only the obsolete
   `service.sh` and `system/vendor` overlay from module
   `nfc-pcsc-adb`, retaining `module.prop` and `sepolicy.rule`. It asks you
   to reboot once so the old Magisk bind mounts are gone.
5. After that reboot, run the same PowerShell command again. It runs
   `adb root` and `adb remount`, installs the HAL, init fragment and VINTF
   manifest into `/vendor`, applies permissions and SELinux labels, and
   verifies the installed files. It does not reboot automatically.
6. Reboot the target.

The installer requires a debuggable/rootable build where `adb root` and
persistent `adb remount` are supported. If `adb remount` fails, stop:
do not try to force-write the read-only vendor partition. The alternative is
to patch/repack the vendor image offline and replace the image used by the
target OS; that path is device/image-specific and is not automated here.

## Verify init service registration

After reboot:

```powershell
.\\adb shell getprop init.svc.nfc-pcsc
.\\adb shell ps -AZ | Select-String "android.hardware.nfc@1.2-service.pcsc"
.\\adb shell lshal | Select-String "android.hardware.nfc@1.2::INfc"
.\\adb logcat -b all -d -v threadtime | Select-String "nfc-pcsc|android.hardware.nfc|avc: denied"
```

Expected first result: `running`. The HIDL `default` instance should appear
in `lshal`. A process alone is not sufficient proof of registration.

The init fragment declares:

- Service: `nfc-pcsc`
- Executable: `/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc`
- Interface: `android.hardware.nfc@1.2::INfc/default`
- SELinux domain: `u:r:hal_nfc_default:s0`

If init does not report `running`, collect the init log and AVC denials
before changing the HAL or protocol tests.

## Transport test (only after service registration)

Start the Windows `nfc-pcsc-bridge.exe`, then run:

```powershell
.\\adb reverse localabstract:nfc-pcsc tcp:37373
```

The Android HAL connects to the abstract Unix socket `nfc-pcsc`. ADB reverse
forwards that connection to the Windows listener at `127.0.0.1:37373`; the
Windows host accesses the physical reader through `winscard.dll`. The HAL
does not create an IPv4 socket. APDU protocol tests are deliberately outside
this installation-only change.
