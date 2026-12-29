#!/usr/bin/env bash
# Build the Android 12L native NFC library and WSA-Next HIDL 1.2 HAL.
# Requires a complete LineageOS 19.1 platform checkout on Linux.
set -Eeuo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
ANDROID_TOP=${ANDROID_BUILD_TOP:-${1:-}}
NFC_SOURCE_BRANCH=lineage-19.1
NFC_SOURCE_REV=4514f6081f3a7ffabfacd83c0330ddbc774a77d5
LINEAGE_MANIFEST_COMMIT=2edb0c1023cd6bd69ea13c4887c91d91a314c684
SOURCE_CUTOFF_UTC=2023-08-24T09:07:12Z
PRODUCT=${NFC_NATIVE_PRODUCT:-aosp_arm64-userdebug}
JOBS=${NFC_BUILD_JOBS:-$(nproc)}
ARTIFACT_DIR=${NFC_NATIVE_OUT:-$ROOT/out/nfc-native}
NFC_DIR=""
ORIGINAL_NFC_HEAD=""
STAGED_HAL=""
CLEANUP_ACTIVE=0

fail() { echo "ERROR: $*" >&2; exit 1; }
cleanup() {
  local rc=$?
  if [[ "$CLEANUP_ACTIVE" == 1 ]]; then
    if [[ -n "$STAGED_HAL" && -d "$STAGED_HAL" ]]; then
      rm -rf "$STAGED_HAL"
    fi
    if [[ -n "$NFC_DIR" && -n "$ORIGINAL_NFC_HEAD" ]]; then
      git -C "$NFC_DIR" reset --hard "$ORIGINAL_NFC_HEAD" >/dev/null 2>&1 || true
      git -C "$NFC_DIR" clean -fd >/dev/null 2>&1 || true
    fi
  fi
  exit "$rc"
}
trap cleanup EXIT INT TERM

[[ -n "$ANDROID_TOP" && -f "$ANDROID_TOP/build/envsetup.sh" ]] || fail "Set ANDROID_BUILD_TOP to a complete Android/LineageOS source tree."
ANDROID_TOP=$(cd "$ANDROID_TOP" && pwd)
NFC_DIR="$ANDROID_TOP/system/nfc"
[[ -e "$NFC_DIR/.git" && -f "$NFC_DIR/src/Android.bp" ]] || fail "Missing system/nfc git checkout or src/Android.bp."
command -v repo >/dev/null || fail "repo tool is required."
MANIFEST_DIR="$ANDROID_TOP/.repo/manifests"
[[ -d "$MANIFEST_DIR" ]] || fail "Missing repo manifest checkout: $MANIFEST_DIR"
ACTUAL_MANIFEST_COMMIT=$(git -C "$MANIFEST_DIR" rev-parse HEAD)
[[ "$ACTUAL_MANIFEST_COMMIT" == "$LINEAGE_MANIFEST_COMMIT" ]] || fail "Manifest checkout is $ACTUAL_MANIFEST_COMMIT; expected $LINEAGE_MANIFEST_COMMIT."
command -v sha256sum >/dev/null || fail "sha256sum is required."
READELF=$(command -v llvm-readelf || command -v readelf || true)
[[ -n "$READELF" ]] || fail "readelf or llvm-readelf is required."
[[ -f "$ROOT/android/nfc-hal/Android.bp" && -f "$ROOT/android/nfc-hal/service.cpp" ]] || fail "Repository NFC HAL source is incomplete."

[[ -z "$(git -C "$NFC_DIR" status --porcelain)" ]] || fail "system/nfc has local changes; refusing to overwrite them."
ORIGINAL_NFC_HEAD=$(git -C "$NFC_DIR" rev-parse HEAD)
CLEANUP_ACTIVE=1
mkdir -p "$ARTIFACT_DIR"

echo "== Resolve system/nfc source at the verified 2023 ROM timestamp cutoff =="
git -C "$NFC_DIR" fetch --no-tags origin "refs/heads/$NFC_SOURCE_BRANCH:refs/remotes/origin/$NFC_SOURCE_BRANCH"
git -C "$NFC_DIR" cat-file -e "$NFC_SOURCE_REV^{commit}" || fail "Pinned NFC source commit is unavailable: $NFC_SOURCE_REV"
git -C "$NFC_DIR" merge-base --is-ancestor "$NFC_SOURCE_REV" "refs/remotes/origin/$NFC_SOURCE_BRANCH" || fail "Pinned NFC commit is not reachable from origin/$NFC_SOURCE_BRANCH."
git -C "$NFC_DIR" checkout --detach "$NFC_SOURCE_REV"
NFC_SOURCE_DATE=$(git -C "$NFC_DIR" show -s --format=%cI "$NFC_SOURCE_REV")
echo "NFC source: $NFC_SOURCE_REV ($NFC_SOURCE_DATE)"
echo "Manifest repository: $LINEAGE_MANIFEST_COMMIT"

echo "== Stage the WSA-Next HAL into the platform tree =="
STAGED_HAL="$ANDROID_TOP/vendor/wsa_next/nfc-hal"
[[ ! -e "$STAGED_HAL" ]] || fail "Refusing to overwrite existing platform path: $STAGED_HAL"
mkdir -p "$(dirname "$STAGED_HAL")"
cp -a "$ROOT/android/nfc-hal" "$STAGED_HAL"
[[ -f "$STAGED_HAL/Android.bp" ]] || fail "HAL staging failed."

echo "== Capture source manifest and patch provenance =="
(cd "$ANDROID_TOP" && repo manifest -r -o "$ARTIFACT_DIR/platform-manifest.xml")
printf '%s\n' "$NFC_SOURCE_REV" > "$ARTIFACT_DIR/system-nfc-commit.txt"
sha256sum "$ROOT/android/nfc-native/patches/"*.patch > "$ARTIFACT_DIR/patches.sha256"

build_targets() {
  local label="$1"
  echo "== Soong build: $label NFC library and custom HIDL HAL =="
  (
    cd "$ANDROID_TOP"
    # shellcheck disable=SC1091
    source build/envsetup.sh
    lunch "$PRODUCT"
    m -j"$JOBS" libnfc-nci android.hardware.nfc@1.2-service.pcsc
    local lib="$ANDROID_PRODUCT_OUT/system/lib64/libnfc-nci.so"
    local hal="$ANDROID_PRODUCT_OUT/system/bin/hw/android.hardware.nfc@1.2-service.pcsc"
    [[ -s "$lib" ]] || { echo "Missing Soong output: $lib" >&2; exit 1; }
    [[ -s "$hal" ]] || { echo "Missing Soong output: $hal" >&2; exit 1; }
    install -D -m 0644 "$lib" "$ARTIFACT_DIR/libnfc-nci-$label.so"
    if [[ "$label" == pristine ]]; then
      install -D -m 0755 "$hal" "$ARTIFACT_DIR/android.hardware.nfc@1.2-service.pcsc"
    fi
  )
}

echo "== Build pristine reference outputs =="
build_targets pristine

echo "== Validate and apply the NFA compatibility patches =="
bash "$ROOT/android/nfc-native/check-patches.sh" "$NFC_DIR"
bash "$ROOT/android/nfc-native/check-patches.sh" "$NFC_DIR" --apply

echo "== Build patched outputs =="
build_targets patched

echo "== Generate ELF and dependency reports =="
for binary in "$ARTIFACT_DIR/libnfc-nci-pristine.so" \
              "$ARTIFACT_DIR/libnfc-nci-patched.so" \
              "$ARTIFACT_DIR/android.hardware.nfc@1.2-service.pcsc"; do
  artifact=$(basename "$binary")
  "$READELF" -h "$binary" > "$ARTIFACT_DIR/$artifact.elf-header.txt"
  "$READELF" -d "$binary" > "$ARTIFACT_DIR/$artifact.dynamic.txt"
  "$READELF" -n "$binary" > "$ARTIFACT_DIR/$artifact.notes.txt"
  "$READELF" --dyn-syms --wide "$binary" > "$ARTIFACT_DIR/$artifact.dynamic-symbols.txt"
  sha256sum "$binary" > "$ARTIFACT_DIR/$artifact.sha256"
done

cat > "$ARTIFACT_DIR/build-info.txt" <<EOF
Device: Samsung SM-T585 / gtaxllte / ARM64
ROM build timestamp UTC: $SOURCE_CUTOFF_UTC
NFC source branch: $NFC_SOURCE_BRANCH
NFC source commit: $NFC_SOURCE_REV
NFC source committer date: $NFC_SOURCE_DATE
LineageOS manifest commit: $LINEAGE_MANIFEST_COMMIT
Soong product: $PRODUCT
Build jobs: $JOBS
Platform manifest: platform-manifest.xml (resolved repo manifest)
Patch checksums: patches.sha256
Outputs: pristine and patched libnfc-nci.so; one custom HIDL 1.2 service
Note: platform manifest projects are recorded but are not all independently date-pinned.
EOF

echo "Build complete: $ARTIFACT_DIR"
echo "The EXIT cleanup restores system/nfc to its original commit and removes the temporary HAL staging directory."
