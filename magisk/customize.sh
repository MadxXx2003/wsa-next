#!/system/bin/sh
ui_print "- NFC PC/SC over ADB"
if [ "$ARCH" != "arm64" ]; then abort "Only arm64-v8a is packaged."; fi
if [ "$API" -lt 32 ]; then abort "Android 12 / API 32 or newer is required."; fi
ui_print "- Android HIDL 1.2 NFC HAL"
ui_print "- HAL startup is handled by the Magisk late_start service."
ui_print "- The module requires the ROM's hal_nfc_default SELinux domain."
ui_print "- Windows host must listen on 127.0.0.1:37373; configure adb reverse after boot."
