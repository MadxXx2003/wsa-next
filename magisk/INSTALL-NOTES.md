# Device-specific installation requirement

Most physical tablets already ship a vendor NFC HAL registering the default NFC instance (AIDL or HIDL). The existing service must be disabled/replaced and its VINTF declaration reconciled for this module to own `android.hardware.nfc.INfc/default`. Service names, manifest placement, SELinux domain, and vendor policy vary by device. Do not flash this generic experimental module until the tablet's current NFC service is inspected.

Collect:
```sh
adb shell getprop ro.build.version.sdk
adb shell getprop ro.product.cpu.abi
adb shell service list | grep -i nfc
adb shell lshal | grep -i nfc
adb shell ls -l /vendor/bin/hw/*nfc* /vendor/etc/init/*nfc* /vendor/etc/vintf/manifest/*nfc* 2>/dev/null
```
