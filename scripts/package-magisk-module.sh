#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HAL="${1:-$ROOT/out/nfc-hal/arm64/android.hardware.nfc@1.2-service.pcsc}"
OUT="${2:-$ROOT/out/nfc-pcsc-adb-magisk.zip}"
[[ -s "$HAL" ]] || { echo "HIDL 1.2 HAL binary not found: $HAL" >&2; exit 2; }
[[ -x "$ROOT/magisk/service.sh" ]] || { echo "Magisk service.sh is missing or not executable" >&2; exit 2; }
[[ -s "$ROOT/magisk/sepolicy.rule" ]] || { echo "Magisk sepolicy.rule is missing" >&2; exit 2; }
[[ -s "$ROOT/magisk/system/product/etc/permissions/android.hardware.nfc.xml" ]] || {
  echo "NFC hardware feature declaration is missing" >&2; exit 2;
}
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
cp -a "$ROOT/magisk/." "$WORK/"
mkdir -p "$WORK/system/vendor/bin/hw" "$WORK/system/vendor/etc/init" \
         "$WORK/system/vendor/etc/vintf/manifest" \
         "$WORK/system/product/etc/permissions"
install -m 0755 "$HAL" "$WORK/system/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc"
install -m 0644 "$ROOT/magisk/system/vendor/etc/init/nfc-pcsc.rc" \
  "$WORK/system/vendor/etc/init/"
install -m 0644 "$ROOT/magisk/system/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml" \
  "$WORK/system/vendor/etc/vintf/manifest/"
install -m 0644 "$ROOT/magisk/system/product/etc/permissions/android.hardware.nfc.xml" \
  "$WORK/system/product/etc/permissions/"
mkdir -p "$(dirname "$OUT")"
(cd "$WORK" && zip -qr "$OUT" .)
unzip -tq "$OUT" >/dev/null
echo "Created and verified $OUT"
