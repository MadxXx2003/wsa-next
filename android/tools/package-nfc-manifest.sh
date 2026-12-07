#!/usr/bin/env bash
# WSA-Next © 2026 Marek Wesołowski
# Package a patched system_ext image while reusing the other Android 15 components upstream.
#
# Usage: package-nfc-manifest.sh <base-manifest.json> <system_ext.vhdx> <out-dir> <version> <x64|arm64> <base-components-url>
set -euo pipefail

BASE_MANIFEST=${1:?base manifest is required}
SYSTEM_EXT=${2:?patched system_ext.vhdx is required}
OUT=${3:?output directory is required}
VERSION=${4:?manifest version is required}
ARCH=${5:?architecture is required}
BASE_URL=${6:?upstream components release URL is required}

[[ -f $BASE_MANIFEST ]] || { echo "Missing base manifest: $BASE_MANIFEST" >&2; exit 2; }
[[ -f $SYSTEM_EXT ]] || { echo "Missing patched system_ext image: $SYSTEM_EXT" >&2; exit 2; }
[[ $ARCH == x64 || $ARCH == arm64 ]] || { echo "Architecture must be x64 or arm64." >&2; exit 2; }
for tool in zstd sha256sum jq stat; do
    command -v "$tool" >/dev/null || { echo "$tool is required." >&2; exit 2; }
done

mkdir -p "$OUT"
PACKED="$OUT/system_ext.vhdx.zst"
MANIFEST="$OUT/manifest.json"

log() { printf '[nfc-package] %s\n' "$*" >&2; }
log "Compressing patched $ARCH system_ext image"
zstd -q -19 --long=31 -T4 -f "$SYSTEM_EXT" -o "$PACKED"

SIZE=$(stat -c %s "$SYSTEM_EXT")
SHA=$(sha256sum "$SYSTEM_EXT" | cut -d' ' -f1)
PACKED_SIZE=$(stat -c %s "$PACKED")
PACKED_SHA=$(sha256sum "$PACKED" | cut -d' ' -f1)

jq -e --arg version "$VERSION" --arg arch "$ARCH" --arg base "$BASE_URL" \
    --argjson size "$SIZE" --arg sha "$SHA" \
    --argjson packed_size "$PACKED_SIZE" --arg packed_sha "$PACKED_SHA" '
    if ([.components[] | select(.id == "system_ext")] | length) != 1
    then error("base manifest must contain exactly one system_ext component")
    else . end
    | .version = $version
    | if $arch == "arm64" then .arch = "arm64" else del(.arch) end
    | del(.app)
    | .components |= map(
        if .id == "system_ext" then
            .url = "system_ext.vhdx.zst"
            | .size = $size
            | .sha256 = $sha
            | .packedSize = $packed_size
            | .packedSha256 = $packed_sha
            | .version = $version
        else
            .url = (if (.url | test("^https?://")) then .url
                   else $base + "/" + (.url | ltrimstr("/")) end)
        end
    )
' "$BASE_MANIFEST" > "$MANIFEST"

log "Wrote $MANIFEST"
log "system_ext: $SIZE bytes -> $PACKED_SIZE bytes"
