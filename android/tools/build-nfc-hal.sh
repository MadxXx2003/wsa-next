#!/usr/bin/env bash
# Build only the Android 12L (API 32) NFC HIDL 1.2 HAL for arm64-v8a.
# The VNDK snapshot supplies Android platform HIDL headers and shared libraries;
# no full AOSP checkout or platform build is required.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
NDK=${ANDROID_NDK_HOME:-}
OUT=${1:-"$ROOT/out/nfc-hal/arm64"}
VNDK_TAG=${VNDK_TAG:-android-12.1.0_r1}
VNDK_REPO=https://android.googlesource.com/platform/prebuilts/vndk/v31
VNDK_URL="$VNDK_REPO/+archive/refs/tags/$VNDK_TAG/arm64.tar.gz"

[[ -n "$SDK" && -d "$SDK" ]] || { echo "ANDROID_HOME is required" >&2; exit 2; }
[[ -n "$NDK" ]] || NDK=$(find "$SDK/ndk" -mindepth 1 -maxdepth 1 -type d | sort -V | tail -1)
CLANG="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++"
SYSROOT="$NDK/toolchains/llvm/prebuilt/linux-x86_64/sysroot"
for f in "$CLANG" "$SYSROOT/usr/include/stdint.h"; do
  [[ -e "$f" ]] || { echo "Missing $f; install Android NDK 27.3.13750724" >&2; exit 2; }
done
for t in curl tar find file; do
  command -v "$t" >/dev/null || { echo "$t is required" >&2; exit 2; }
done

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
VNDK="$WORK/vndk"
mkdir -p "$VNDK" "$OUT"
echo "Downloading Android 12L VNDK snapshot: $VNDK_TAG"
curl --retry 3 --retry-delay 2 -fsSL "$VNDK_URL" -o "$WORK/vndk-arm64.tar.gz"
tar -xzf "$WORK/vndk-arm64.tar.gz" -C "$VNDK"

# Resolve the generated HIDL headers from the snapshot instead of generating
# them with a different platform version's hidl-gen.
INFC_HEADER=$(find "$VNDK" -type f -path '*/android/hardware/nfc/1.2/INfc.h' -print -quit)
[[ -n "$INFC_HEADER" ]] || {
  echo "Android HIDL 1.2 INfc.h not found in VNDK snapshot $VNDK_TAG" >&2
  exit 1
}
HIDL_INCLUDE_ROOT="${INFC_HEADER%/android/hardware/nfc/1.2/INfc.h}"
mapfile -t INCLUDE_DIRS < <(find "$VNDK" -type d -name include -print)
mapfile -t GENERATED_DIRS < <(find "$VNDK" -type d -name gen -print)
LIB_DIRS=()
for lib in android.hardware.nfc@1.0.so android.hardware.nfc@1.1.so \
           android.hardware.nfc@1.2.so libhidlbase.so libutils.so liblog.so; do
  found=$(find "$VNDK" -type f -name "$lib" -print -quit)
  [[ -n "$found" ]] || { echo "Required Android 12L platform library missing from VNDK: $lib" >&2; exit 1; }
  LIB_DIRS+=("$(dirname "$found")")
done
mapfile -t UNIQUE_LIB_DIRS < <(printf '%s\n' "${LIB_DIRS[@]}" | sort -u)

INCLUDE_FLAGS=(-I "$HIDL_INCLUDE_ROOT" -I "$ROOT/android/nfc-hal")
for dir in "${INCLUDE_DIRS[@]}" "${GENERATED_DIRS[@]}"; do INCLUDE_FLAGS+=(-I "$dir"); done
LIB_FLAGS=()
for dir in "${UNIQUE_LIB_DIRS[@]}"; do LIB_FLAGS+=(-L "$dir"); done

mkdir -p "$OUT"
"$CLANG" --target=aarch64-linux-android32 --sysroot="$SYSROOT" \
  -D__ANDROID_API__=32 -std=c++20 -O2 -fPIE -pie -fexceptions -frtti \
  -Wall -Wextra -Werror -Wno-unused-parameter \
  "${INCLUDE_FLAGS[@]}" \
  "$ROOT/android/nfc-hal/PcscNfc.cpp" "$ROOT/android/nfc-hal/service.cpp" \
  "${LIB_FLAGS[@]}" -Wl,--no-undefined -Wl,-z,relro -Wl,-z,now \
  -l:android.hardware.nfc@1.2.so -l:android.hardware.nfc@1.1.so \
  -l:android.hardware.nfc@1.0.so -lhidlbase -lutils -llog \
  -ldl \
  -o "$OUT/android.hardware.nfc@1.2-service.pcsc"

file "$OUT/android.hardware.nfc@1.2-service.pcsc"
