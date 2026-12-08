#!/system/bin/sh
ui_print "- NFC PC/SC over ADB"
if [ "$ARCH" != "arm64" ]; then abort "Only arm64-v8a is packaged."; fi
if [ "$API" -lt 32 ]; then abort "Android 12 / API 32 or newer is required."; fi
ui_print "- Android HIDL 1.2 NFC HAL"
ui_print "- This module supplies SELinux policy, NFC feature declaration, and NFC framework watchdog."
ui_print "- Install the vendor HAL/init/VINTF payload with install-vendor-hal.ps1, then reboot."
ui_print "- The HAL must be registered by Android init from /vendor/etc/init/nfc-pcsc.rc."
ui_print "- The Windows bridge now supervises ADB, root (when supported), reverse forwarding, and NFC boot recovery."
