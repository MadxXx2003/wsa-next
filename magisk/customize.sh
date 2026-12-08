#!/system/bin/sh
ui_print "- NFC PC/SC over ADB"
if [ "$ARCH" != "arm64" ]; then abort "Only arm64-v8a is packaged."; fi
if [ "$API" -lt 32 ]; then abort "Android 12 / API 32 or newer is required."; fi
ui_print "- Android HIDL NFC HAL 1.2"
ui_print "! The ROM must support android.hardware.nfc@1.2::INfc."
ui_print "! Verify stock NFC service/VINTF conflicts before enabling this module."
