#!/system/bin/sh
ui_print "- NFC PC/SC over ADB"
if [ "$ARCH" != "arm64" ]; then abort "Only arm64-v8a is packaged."; fi
if [ "$API" -lt 35 ]; then abort "Android 15 / API 35 or newer is required."; fi
ui_print "! Experimental: this module registers android.hardware.nfc.INfc/default."
ui_print "! The tablet's existing NFC HAL must be disabled or replaced first."
