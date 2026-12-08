#!/usr/bin/env bash
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
HAL="${1:-$ROOT/out/nfc-hal/arm64/android.hardware.nfc-service.pcsc}"
OUT="${2:-$ROOT/out/nfc-pcsc-adb-magisk.zip}"
[[ -s "$HAL" ]] || { echo "HAL binary not found: $HAL" >&2; exit 2; }
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
cp -a "$ROOT/magisk/." "$WORK/"
mkdir -p "$WORK/system/bin/hw" "$WORK/system/etc/init/hw" "$WORK/system/etc/vintf/manifest"
install -m 0755 "$HAL" "$WORK/system/bin/hw/android.hardware.nfc-service.pcsc"
install -m 0644 "$ROOT/magisk/system/etc/init/hw/init.nfc-pcsc.rc" "$WORK/system/etc/init/hw/"
install -m 0644 "$ROOT/magisk/system/etc/vintf/manifest/manifest_nfc_pcsc.xml" "$WORK/system/etc/vintf/manifest/"
mkdir -p "$(dirname "$OUT")"
(cd "$WORK" && zip -qr "$OUT" .)
echo "Created $OUT"
