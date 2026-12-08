#!/usr/bin/env bash
# Build only the Android 12L (API 32) NFC HIDL 1.2 HAL for arm64-v8a.
# Android 12L's VNDK v31 snapshot does not export the legacy NFC HIDL
# generated headers/interface libraries. HIDL 1.2 is frozen, so use its
# generated API artifacts from the v30 snapshot while using v31 platform
# headers and runtime libraries for the Android 12L toolchain.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
NDK=${ANDROID_NDK_HOME:-}
OUT=${1:-"$ROOT/out/nfc-hal/arm64"}
VNDK_TAG=${VNDK_TAG:-android-12.1.0_r1}
VNDK_BASE_REPO=https://android.googlesource.com/platform/prebuilts/vndk/v31
VNDK_BASE_URL="$VNDK_BASE_REPO/+archive/refs/tags/$VNDK_TAG/arm64.tar.gz"
# These immutable VNDK v30 snapshots contain the frozen NFC HIDL 1.2
# generated headers (x86_64; architecture-independent) and arm64 interface .so files.
NFC_HEADERS_URL=https://android.googlesource.com/platform/prebuilts/vndk/v30/+archive/68f677b4f959ebacdc4a4bc0d16d302b6c9de4d9/x86_64.tar.gz
NFC_LIBS_URL=https://android.googlesource.com/platform/prebuilts/vndk/v30/+archive/8252d85f0f7d0ea3263ab36dda6200e1ad3900e8/arm64.tar.gz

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
BASE="$WORK/vndk31"
NFC_HEADERS="$WORK/nfc-hidl-headers"
NFC_LIBS="$WORK/nfc-hidl-libs"
BIONIC_HEADERS="$WORK/bionic-libc-include"
mkdir -p "$BASE" "$NFC_HEADERS" "$NFC_LIBS" "$BIONIC_HEADERS" "$OUT"

echo "Downloading Android 12L VNDK v31 snapshot: $VNDK_TAG"
curl --retry 3 --retry-delay 2 -fsSL "$VNDK_BASE_URL" -o "$WORK/vndk31-arm64.tar.gz"
tar -xzf "$WORK/vndk31-arm64.tar.gz" -C "$BASE"

echo "Downloading Android 12L Bionic public C headers"
curl --retry 3 --retry-delay 2 -fsSL \
  "https://android.googlesource.com/platform/bionic/+archive/refs/tags/android-12.1.0_r1/libc/include.tar.gz" \
  -o "$WORK/bionic-libc-include.tar.gz"
tar -xzf "$WORK/bionic-libc-include.tar.gz" -C "$BIONIC_HEADERS"

echo "Downloading frozen NFC HIDL 1.2 generated headers and arm64 interface libraries"
curl --retry 3 --retry-delay 2 -fsSL "$NFC_HEADERS_URL" -o "$WORK/nfc-hidl-headers.tar.gz"
tar -xzf "$WORK/nfc-hidl-headers.tar.gz" -C "$NFC_HEADERS"
curl --retry 3 --retry-delay 2 -fsSL "$NFC_LIBS_URL" -o "$WORK/nfc-hidl-libs.tar.gz"
tar -xzf "$WORK/nfc-hidl-libs.tar.gz" -C "$NFC_LIBS"

# Resolve the generated HIDL headers from the frozen 1.2 interface snapshot.
INFC_HEADER=$(find "$NFC_HEADERS" -type f -path '*/android/hardware/nfc/1.2/INfc.h' -print -quit)
[[ -n "$INFC_HEADER" ]] || {
  echo "Frozen Android HIDL 1.2 INfc.h not found in the v30 header snapshot" >&2
  find "$NFC_HEADERS" -iname '*nfc*' -print | head -80 >&2 || true
  exit 1
}
HIDL_INCLUDE_ROOT="${INFC_HEADER%/android/hardware/nfc/1.2/INfc.h}"
# Use NDK libc++/bionic headers first. VNDK platform headers are added
# after the NDK sysroot so they cannot shadow libc++'s standard C headers.
SYSTEM_INCLUDE_DIRS=(
  "$BASE/include/system/libhidl/base/include"
  "$BASE/include/system/libhidl/transport/include"
  "$BASE/include/system/libhwbinder/include"
  "$BASE/include/system/libfmq/base"
  "$BASE/include/system/libbase/include"
  "$BASE/include/external/fmtlib/include"
  "$BASE/include/system/core/libutils/include"
  "$BASE/include/system/unwinding/libbacktrace/include"
  "$BASE/include/system/logging/liblog/include_vndk"
  "$BASE/include/system/core/libsystem/include"
  "$BASE/include/system/core/libcutils/include_outside_system"
  "$BASE/include/system/core/libprocessgroup/include"
  "$BASE/include/system/core/libcutils/include"
)
mapfile -t GENERATED_DIRS < <(find "$BASE" "$NFC_HEADERS" -type d -name gen -print)

LIB_DIRS=()
for lib in android.hardware.nfc@1.0.so android.hardware.nfc@1.1.so android.hardware.nfc@1.2.so; do
  found=$(find "$NFC_LIBS" -type f -path "*/arch-arm64-armv8-a/shared/*" -name "$lib" -print -quit)
  [[ -n "$found" ]] || { echo "Required frozen NFC HIDL library missing: $lib" >&2; exit 1; }
  LIB_DIRS+=("$(dirname "$found")")
done
for lib in libhidlbase.so libutils.so liblog.so libc++.so; do
  found=$(find "$BASE" -type f -path "*/arch-arm64-armv8-a/shared/*" -name "$lib" -print -quit)
  [[ -n "$found" ]] || { echo "Required Android 12L platform library missing: $lib" >&2; exit 1; }
  LIB_DIRS+=("$(dirname "$found")")
done
mapfile -t UNIQUE_LIB_DIRS < <(printf '%s\n' "${LIB_DIRS[@]}" | sort -u)

# Generated HIDL headers are treated as system headers: their frozen output
# triggers -Winconsistent-missing-override under modern Clang despite being valid.
# NDK libc++ is normally isolated as std::__ndk1, while platform HIDL
# libraries use std::__1. Reuse the NDK headers but patch only its ABI namespace
# config, then link the platform libc++.so. This avoids mixing platform libc++
# headers with NDK bionic headers and keeps the C++ ABI consistent with HIDL.
# Compile against the same platform libc++ headers and ABI as the Android 12L
# HIDL/VNDK shared libraries. Do not rewrite the NDK libc++ ABI namespace:
# mixing an altered NDK STL with platform HIDL headers causes broken declarations.
PLATFORM_LIBCXX_INCLUDE="$BASE/include/external/libcxx/include"
PLATFORM_LIBCXXABI_INCLUDE="$BASE/include/external/libcxxabi/include"
[[ -d "$PLATFORM_LIBCXX_INCLUDE" && -d "$PLATFORM_LIBCXXABI_INCLUDE" ]] || {
  echo "Android 12L platform libc++ headers missing from VNDK snapshot" >&2
  exit 1
}

# Use Android 12L's own Bionic public headers with its platform libc++ headers.
# A newer NDK's ctype.h adds locale *_l inline functions that conflict with
# Android 12L libc++'s compatibility fallbacks. Keep NDK headers afterward for
# newer compiler/runtime support headers not exported by the platform snapshot.
INCLUDE_FLAGS=(-isystem "$PLATFORM_LIBCXX_INCLUDE"
  -isystem "$PLATFORM_LIBCXXABI_INCLUDE"
  -isystem "$BIONIC_HEADERS"
  -isystem "$SYSROOT/usr/include/aarch64-linux-android"
  -isystem "$SYSROOT/usr/include"
  -isystem "$HIDL_INCLUDE_ROOT" -I "$ROOT/android/nfc-hal")
for dir in "${GENERATED_DIRS[@]}"; do INCLUDE_FLAGS+=(-isystem "$dir"); done
for dir in "${SYSTEM_INCLUDE_DIRS[@]}"; do
  [[ -d "$dir" ]] && INCLUDE_FLAGS+=(-isystem "$dir")
done
LIB_FLAGS=()
for dir in "${UNIQUE_LIB_DIRS[@]}"; do LIB_FLAGS+=(-L "$dir"); done

"$CLANG" --target=aarch64-linux-android32 --sysroot="$SYSROOT" \
  -std=c++20 -O2 -fPIE -pie -fexceptions -fno-rtti -nostdlib++ \
  -Wall -Wextra -Werror -Wno-unused-parameter -Wno-deprecated-declarations -Wno-sign-compare \
  "${INCLUDE_FLAGS[@]}" \
  "$ROOT/android/nfc-hal/PcscNfc.cpp" "$ROOT/android/nfc-hal/service.cpp" \
  "${LIB_FLAGS[@]}" -Wl,--no-undefined -Wl,-z,relro -Wl,-z,now \
  -l:android.hardware.nfc@1.2.so -l:android.hardware.nfc@1.1.so \
  -l:android.hardware.nfc@1.0.so -lhidlbase -lutils -llog -lc++ \
  -ldl \
  -o "$OUT/android.hardware.nfc@1.2-service.pcsc"

file "$OUT/android.hardware.nfc@1.2-service.pcsc"
