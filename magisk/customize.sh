#!/system/bin/sh
ui_print "- NFC PC/SC over ADB"
if [ "$ARCH" != "arm64" ]; then abort "Only arm64-v8a is packaged."; fi
if [ "$API" -lt 32 ]; then abort "Android 12 / API 32 or newer is required."; fi
ui_print "! Built against Android 12L NFC AIDL interface V1."
ui_print "! Device-specific service registration and SELinux integration still need validation."
