#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT="${1:-$ROOT/out/nfc-pcsc-adb-magisk.zip}"

# The module supplies policy, feature declaration, and the NFC framework watchdog.
# The HAL executable, init service, and VINTF manifest are installed into /vendor.
[[ -s "$ROOT/magisk/module.prop" ]]
[[ -s "$ROOT/magisk/sepolicy.rule" ]]
[[ -s "$ROOT/magisk/system/product/etc/permissions/android.hardware.nfc.xml" ]]
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp "$ROOT/magisk/module.prop" "$ROOT/magisk/customize.sh" "$ROOT/magisk/sepolicy.rule" "$ROOT/magisk/service.sh" "$WORK/"
mkdir -p "$WORK/system/product/etc/permissions"
install -m 0644 "$ROOT/magisk/system/product/etc/permissions/android.hardware.nfc.xml" \
  "$WORK/system/product/etc/permissions/android.hardware.nfc.xml"
mkdir -p "$(dirname "$OUT")"
(cd "$WORK" && zip -qr "$OUT" .)
unzip -tq "$OUT" >/dev/null
echo "Created NFC PC/SC Magisk module: $OUT"
