#!/usr/bin/env bash
# Build pristine and WSA-Next-patched Android 12L ARM64 libnfc-nci from Soong.
# Run inside a complete LineageOS 19.1 platform checkout.
set -euo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
ANDROID_TOP=${ANDROID_BUILD_TOP:-${1:-}}
NFC_SOURCE_BRANCH=lineage-19.1
# Exact ro.build.date.utc value from the installed SM-T585 ROM.
SOURCE_CUTOFF_UTC=2023-08-24T09:07:12Z
NFC_DIR=""
ARTIFACT_DIR="${NFC_NATIVE_OUT:-$ROOT/out/nfc-native}"
PRODUCT=${NFC_NATIVE_PRODUCT:-aosp_arm64-userdebug}
JOBS=${NFC_BUILD_JOBS:-$(nproc)}

fail() { echo "ERROR: $*" >&2; exit 1; }

[[ -n "$ANDROID_TOP" && -f "$ANDROID_TOP/build/envsetup.sh" ]] || fail "Set ANDROID_BUILD_TOP to a complete Android/LineageOS source tree."
ANDROID_TOP=$(cd "$ANDROID_TOP" && pwd)
NFC_DIR="$ANDROID_TOP/system/nfc"
[[ -e "$NFC_DIR/.git" ]] || fail "Missing git checkout: $NFC_DIR"
[[ -f "$NFC_DIR/src/Android.bp" ]] || fail "Missing system/nfc/src/Android.bp"
command -v repo >/dev/null || fail "repo tool is required in PATH."
command -v sha256sum >/dev/null || fail "sha256sum is required."
command -v readelf >/dev/null || command -v llvm-readelf >/dev/null || fail "readelf or llvm-readelf is required."

mkdir -p "$ARTIFACT_DIR"
echo "== Selecting system/nfc from $NFC_SOURCE_BRANCH at or before $SOURCE_CUTOFF_UTC =="
[[ -z "$(git -C "$NFC_DIR" status --porcelain)" ]] || fail "system/nfc has local changes; refusing to overwrite them."
git -C "$NFC_DIR" fetch --no-tags origin "refs/heads/$NFC_SOURCE_BRANCH:refs/remotes/origin/$NFC_SOURCE_BRANCH"
NFC_SOURCE_REV=$(git -C "$NFC_DIR" rev-list -1 --before="$SOURCE_CUTOFF_UTC" "refs/remotes/origin/$NFC_SOURCE_BRANCH")
[[ -n "$NFC_SOURCE_REV" ]] || fail "No $NFC_SOURCE_BRANCH commit exists at or before $SOURCE_CUTOFF_UTC."
git -C "$NFC_DIR" checkout --detach "$NFC_SOURCE_REV"
[[ -z "$(git -C "$NFC_DIR" status --porcelain)" ]] || fail "system/nfc is not clean after checkout."
NFC_SOURCE_DATE=$(git -C "$NFC_DIR" show -s --format=%cI "$NFC_SOURCE_REV")
echo "Selected system/nfc commit: $NFC_SOURCE_REV ($NFC_SOURCE_DATE)"

echo "== Recording the resolved platform manifest =="
(
  cd "$ANDROID_TOP"
  repo manifest -r -o "$ARTIFACT_DIR/platform-manifest.xml"
)
git -C "$NFC_DIR" rev-parse HEAD > "$ARTIFACT_DIR/system-nfc-commit.txt"
sha256sum "$ROOT/android/nfc-native/patches/"*.patch > "$ARTIFACT_DIR/patches.sha256"

build_module() {
  local label="$1"
  echo "== Building $label ($PRODUCT) =="
  (
    cd "$ANDROID_TOP"
    # shellcheck disable=SC1091
    source build/envsetup.sh
    lunch "$PRODUCT"
    m -j"$JOBS" libnfc-nci
    [[ -f "$ANDROID_PRODUCT_OUT/system/lib64/libnfc-nci.so" ]] || {
      echo "Soong completed but libnfc-nci.so was not found under $ANDROID_PRODUCT_OUT" >&2
      exit 1
    }
    install -D -m 0644 "$ANDROID_PRODUCT_OUT/system/lib64/libnfc-nci.so" \
      "$ARTIFACT_DIR/libnfc-nci-$label.so"
  )
}

echo "== Building unmodified reference library =="
build_module pristine

echo "== Applying the reviewed WSA-Next NFA patches =="
bash "$ROOT/android/nfc-native/check-patches.sh" "$NFC_DIR"
bash "$ROOT/android/nfc-native/check-patches.sh" "$NFC_DIR" --apply

echo "== Building patched native library =="
build_module patched

READELF=$(command -v llvm-readelf || command -v readelf)
for variant in pristine patched; do
  binary="$ARTIFACT_DIR/libnfc-nci-$variant.so"
  "$READELF" -h "$binary" > "$ARTIFACT_DIR/$variant.elf-header.txt"
  "$READELF" -d "$binary" > "$ARTIFACT_DIR/$variant.dynamic.txt"
  "$READELF" -n "$binary" > "$ARTIFACT_DIR/$variant.notes.txt"
  "$READELF" --dyn-syms --wide "$binary" > "$ARTIFACT_DIR/$variant.dynamic-symbols.txt"
  sha256sum "$binary" > "$ARTIFACT_DIR/$variant.sha256"
done

cat > "$ARTIFACT_DIR/build-info.txt" <<EOF
Build target: $PRODUCT
Source cutoff UTC: $SOURCE_CUTOFF_UTC
NFC source branch: $NFC_SOURCE_BRANCH
NFC source commit: $NFC_SOURCE_REV
NFC source committer date: $NFC_SOURCE_DATE
NFC source HEAD: $(cat "$ARTIFACT_DIR/system-nfc-commit.txt")
Platform manifest: platform-manifest.xml (resolved repo manifest)
Patch checksums: patches.sha256
Outputs:
  libnfc-nci-pristine.so
  libnfc-nci-patched.so
EOF

echo "Build complete. Both libraries and ELF audit reports are in: $ARTIFACT_DIR"
echo "No device files were modified."
