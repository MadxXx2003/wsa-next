#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HAL="${1:-$ROOT/out/nfc-hal/arm64/android.hardware.nfc@1.2-service.pcsc}"
OUT="${2:-$ROOT/out/nfc-pcsc-vendor-installer.zip}"
[[ -s "$HAL" ]] || { echo "HIDL 1.2 HAL binary not found: $HAL" >&2; exit 2; }
WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$WORK/payload/vendor/bin/hw" "$WORK/payload/vendor/etc/init" "$WORK/payload/vendor/etc/vintf/manifest"
install -m 0755 "$HAL" "$WORK/payload/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc"
install -m 0644 "$ROOT/magisk/system/vendor/etc/init/nfc-pcsc.rc" "$WORK/payload/vendor/etc/init/nfc-pcsc.rc"
install -m 0644 "$ROOT/magisk/system/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml" "$WORK/payload/vendor/etc/vintf/manifest/manifest_nfc_pcsc.xml"
install -m 0644 "$ROOT/scripts/install-vendor-hal.ps1" "$WORK/install-vendor-hal.ps1"
mkdir -p "$(dirname "$OUT")"
(cd "$WORK" && zip -qr "$OUT" .)
unzip -tq "$OUT" >/dev/null
echo "Created and verified $OUT"
