#!/usr/bin/env bash
# Build only Android 12L libnfc-nci (pristine and WSA-Next patched variants).
# The source tree must contain the pinned platform dependency closure and
# device/wsa_next/nfc product files.
set -Eeuo pipefail

ROOT=$(cd "$(dirname "${BASH_SOURCE[0]}")/../.." && pwd)
ANDROID_TOP=${ANDROID_BUILD_TOP:-${1:-}}
NFC_SOURCE_REV=4514f6081f3a7ffabfacd83c0330ddbc774a77d5
LINEAGE_MANIFEST_COMMIT=2edb0c1023cd6bd69ea13c4887c91d91a314c684
PRODUCT=nfc_arm64-userdebug
JOBS=${NFC_BUILD_JOBS:-2}
ARTIFACT_DIR=${NFC_NATIVE_OUT:-$ROOT/out/nfc-native-minimal}
PINNED_MANIFEST_XML=${PINNED_MANIFEST_XML:-}
NFC_DIR=""
ORIGINAL_NFC_HEAD=""
LINEAGE_ENVSETUP=""
LINEAGE_ENVSETUP_BACKUP=""
LINEAGE_ENVSETUP_WAS_PRESENT=0
LINEAGE_ENVSETUP_MODIFIED=0
ROOMSERVICE="$ANDROID_TOP/vendor/lineage/build/tools/roomservice.py"
ROOMSERVICE_BACKUP=""
ROOMSERVICE_WAS_PRESENT=0
ROOMSERVICE_CREATED=0
CLEANUP_ACTIVE=0

fail() { echo "ERROR: $*" >&2; exit 1; }
cleanup() {
  local rc=$?
  if [[ "$CLEANUP_ACTIVE" == 1 ]]; then
    if [[ -n "$NFC_DIR" && -n "$ORIGINAL_NFC_HEAD" ]]; then
      git -C "$NFC_DIR" reset --hard "$ORIGINAL_NFC_HEAD" >/dev/null 2>&1 || true
      git -C "$NFC_DIR" clean -fd >/dev/null 2>&1 || true
    fi
    if [[ "$ROOMSERVICE_CREATED" == 1 ]]; then
      if [[ "$ROOMSERVICE_WAS_PRESENT" == 1 ]]; then
        cp -p "$ROOMSERVICE_BACKUP" "$ROOMSERVICE"
        rm -f "$ROOMSERVICE_BACKUP"
      else
        rm -f "$ROOMSERVICE"
        rmdir --ignore-fail-on-non-empty "$(dirname "$ROOMSERVICE")" 2>/dev/null || true
        rmdir --ignore-fail-on-non-empty "$(dirname "$(dirname "$ROOMSERVICE")")" 2>/dev/null || true
        rmdir --ignore-fail-on-non-empty "$(dirname "$(dirname "$(dirname "$ROOMSERVICE")")")" 2>/dev/null || true
      fi
    fi
    if [[ "$LINEAGE_ENVSETUP_MODIFIED" == 1 ]]; then
      if [[ "$LINEAGE_ENVSETUP_WAS_PRESENT" == 1 ]]; then
        cp -p "$LINEAGE_ENVSETUP_BACKUP" "$LINEAGE_ENVSETUP"
        rm -f "$LINEAGE_ENVSETUP_BACKUP"
      else
        rm -f "$LINEAGE_ENVSETUP"
        rmdir --ignore-fail-on-non-empty "$(dirname "$LINEAGE_ENVSETUP")" 2>/dev/null || true
        rmdir --ignore-fail-on-non-empty "$(dirname "$(dirname "$LINEAGE_ENVSETUP")")" 2>/dev/null || true
      fi
    fi
  fi
  exit "$rc"
}
trap cleanup EXIT INT TERM

[[ -n "$ANDROID_TOP" && -f "$ANDROID_TOP/build/envsetup.sh" ]] || fail "Set ANDROID_BUILD_TOP to the Android 12L source tree."
ANDROID_TOP=$(cd "$ANDROID_TOP" && pwd)
NFC_DIR="$ANDROID_TOP/system/nfc"
LINEAGE_ENVSETUP="$ANDROID_TOP/vendor/lineage/build/envsetup.sh"
[[ -e "$NFC_DIR/.git" && -f "$NFC_DIR/src/Android.bp" ]] || fail "Missing system/nfc checkout."
[[ -f "$ANDROID_TOP/device/wsa_next/nfc/AndroidProducts.mk" ]] || fail "Missing minimal nfc_arm64 product files."
command -v repo >/dev/null || fail "repo tool is required."
[[ -d "$ANDROID_TOP/.repo/manifests" ]] || fail "Missing repo manifest checkout."
actual_manifest=$(git -C "$ANDROID_TOP/.repo/manifests" rev-parse HEAD)
[[ "$actual_manifest" == "$LINEAGE_MANIFEST_COMMIT" ]] || fail "Manifest is $actual_manifest, expected $LINEAGE_MANIFEST_COMMIT."
[[ "$(git -C "$NFC_DIR" rev-parse HEAD)" == "$NFC_SOURCE_REV" ]] || fail "system/nfc is not at pinned revision $NFC_SOURCE_REV."
[[ -z "$(git -C "$NFC_DIR" status --porcelain)" ]] || fail "system/nfc has local changes; refusing to overwrite them."
ORIGINAL_NFC_HEAD=$(git -C "$NFC_DIR" rev-parse HEAD)
CLEANUP_ACTIVE=1
mkdir -p "$ARTIFACT_DIR"

# build/make sources the Lineage shell overlay. The isolated product must not
# run Lineage roomservice/device auto-fetch logic. Preserve and restore it.
mkdir -p "$(dirname "$LINEAGE_ENVSETUP")"
if [[ -f "$LINEAGE_ENVSETUP" ]]; then
  LINEAGE_ENVSETUP_BACKUP=$(mktemp)
  cp -p "$LINEAGE_ENVSETUP" "$LINEAGE_ENVSETUP_BACKUP"
  LINEAGE_ENVSETUP_WAS_PRESENT=1
fi
LINEAGE_ENVSETUP_MODIFIED=1
printf '%s\n' '# Deliberately empty for the isolated WSA-Next NFC product.' > "$LINEAGE_ENVSETUP"
# Lineage 19.1 envsetup.sh calls roomservice.py for every lunch product.
# Install a temporary no-op to prevent network auto-fetch for this local product.
mkdir -p "$(dirname "$ROOMSERVICE")"
if [[ -e "$ROOMSERVICE" ]]; then
  ROOMSERVICE_BACKUP=$(mktemp)
  cp -p "$ROOMSERVICE" "$ROOMSERVICE_BACKUP"
  ROOMSERVICE_WAS_PRESENT=1
fi
ROOMSERVICE_CREATED=1
cat > "$ROOMSERVICE" <<'ROOMSERVICE_EOF'
#!/usr/bin/env python3
# Intentional no-op: the build uses a local, explicitly pinned product.
raise SystemExit(0)
ROOMSERVICE_EOF
chmod 0755 "$ROOMSERVICE"

echo "== Record exact source and patch provenance =="
[[ -n "$PINNED_MANIFEST_XML" && -s "$PINNED_MANIFEST_XML" ]] || fail "Set PINNED_MANIFEST_XML to the exact manifest XML captured during repo init."
install -m 0644 "$PINNED_MANIFEST_XML" "$ARTIFACT_DIR/platform-manifest.xml"
sha256sum "$ARTIFACT_DIR/platform-manifest.xml" > "$ARTIFACT_DIR/platform-manifest.sha256"
# Record commits only for projects actually synced into this partial checkout.
(cd "$ANDROID_TOP" && repo forall -c 'printf "%s %s\\n" "$REPO_PATH" "$(git rev-parse HEAD)"') | sort > "$ARTIFACT_DIR/synced-project-commits.txt"
printf '%s\n' "$NFC_SOURCE_REV" > "$ARTIFACT_DIR/system-nfc-commit.txt"
sha256sum "$ROOT/android/nfc-native/patches/"*.patch > "$ARTIFACT_DIR/patches.sha256"

build_library() {
  local label="$1"
  echo "== Soong build: $label libnfc-nci =="
  (
    cd "$ANDROID_TOP"
    set +u
    # shellcheck disable=SC1091
    source build/envsetup.sh
    lunch "$PRODUCT"
    m -j"$JOBS" libnfc-nci
    local lib="$ANDROID_PRODUCT_OUT/system/lib64/libnfc-nci.so"
    [[ -s "$lib" ]] || { echo "Missing Soong output: $lib" >&2; exit 1; }
    install -D -m 0644 "$lib" "$ARTIFACT_DIR/libnfc-nci-$label.so"
  )
  sha256sum "$ARTIFACT_DIR/libnfc-nci-$label.so" | tee "$ARTIFACT_DIR/$label.sha256"
}

build_library pristine
bash "$ROOT/android/nfc-native/check-patches.sh" "$NFC_DIR"
bash "$ROOT/android/nfc-native/check-patches.sh" "$NFC_DIR" --apply
build_library patched

READELF=$(command -v llvm-readelf || command -v readelf || true)
[[ -n "$READELF" ]] || fail "readelf or llvm-readelf is required."
for binary in "$ARTIFACT_DIR/libnfc-nci-pristine.so" "$ARTIFACT_DIR/libnfc-nci-patched.so"; do
  name=$(basename "$binary")
  "$READELF" -h "$binary" > "$ARTIFACT_DIR/$name.elf-header.txt"
  "$READELF" -d "$binary" > "$ARTIFACT_DIR/$name.dynamic.txt"
  "$READELF" --dyn-syms --wide "$binary" > "$ARTIFACT_DIR/$name.dynamic-symbols.txt"
done

cat > "$ARTIFACT_DIR/build-info.txt" <<EOF
Target: libnfc-nci only
Device compatibility target: Samsung SM-T585 / Android 12L / API 32 / ARM64
NFC source commit: $NFC_SOURCE_REV
LineageOS manifest commit: $LINEAGE_MANIFEST_COMMIT
Product: $PRODUCT
Build jobs: $JOBS
Patch checksums: patches.sha256
No NFC HAL, system image, vendor image, kernel, recovery, or ROM target was built.
EOF

echo "Build complete: $ARTIFACT_DIR"
