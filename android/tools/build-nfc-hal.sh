#!/usr/bin/env bash
# Build the standalone Android 15 NFC AIDL HAL for arm64-v8a.
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SDK=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
NDK=${ANDROID_NDK_HOME:-}
OUT=${1:-"$ROOT/out/nfc-hal/arm64"}
[[ -n "$SDK" && -d "$SDK" ]] || { echo "ANDROID_HOME is required" >&2; exit 2; }
[[ -n "$NDK" ]] || NDK=$(find "$SDK/ndk" -mindepth 1 -maxdepth 1 -type d | sort -V | tail -1)
TOOLS="$SDK/build-tools/35.0.0"; PLATFORM="$SDK/platforms/android-35"
AIDL="$TOOLS/aidl"; CLANG="$NDK/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++"
SYSIMG="$SDK/system-images/android-35/google_apis/arm64-v8a/system.img"
for f in "$AIDL" "$CLANG" "$SYSIMG"; do [[ -e "$f" ]] || { echo "Missing $f; install build-tools;35.0.0, platforms;android-35, NDK and system-images;android-35;google_apis;arm64-v8a" >&2; exit 2; }; done
for t in curl tar debugfs simg2img; do command -v "$t" >/dev/null || { echo "$t is required" >&2; exit 2; }; done
WORK=$(mktemp -d); trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT" "$WORK/aidl" "$WORK/binder" "$WORK/gen/src" "$WORK/gen/include"
curl -fsSL "https://android.googlesource.com/platform/frameworks/native/+archive/refs/tags/android-15.0.0_r36/libs/binder/ndk/include_platform.tar.gz" -o "$WORK/binder.tgz"
tar -xzf "$WORK/binder.tgz" -C "$WORK/binder"
BINDER_MANAGER=$(find "$WORK/binder" -path '*/android/binder_manager.h' -print -quit)
[[ -n "$BINDER_MANAGER" ]] || { echo "Platform Binder NDK headers were not found" >&2; exit 1; }
BINDER_INCLUDE=${BINDER_MANAGER%/android/binder_manager.h}
curl -fsSL "https://android.googlesource.com/platform/hardware/interfaces/+archive/refs/tags/android-15.0.0_r36/nfc/aidl.tar.gz" -o "$WORK/aidl.tgz"
tar -xzf "$WORK/aidl.tgz" -C "$WORK/aidl"
AIDL_INFC=$(find "$WORK/aidl" -path '*/aidl_api/android.hardware.nfc/current/android/hardware/nfc/INfc.aidl' -print -quit)
[[ -n "$AIDL_INFC" ]] || { echo "Android 15 NFC AIDL sources not found" >&2; exit 1; }
APIROOT=${AIDL_INFC%/android/hardware/nfc/INfc.aidl}
mapfile -t AIDL_FILES < <(find "$APIROOT/android/hardware/nfc" -maxdepth 1 -name '*.aidl' -type f | sort)
"$AIDL" --lang=ndk --structured --stability=vintf --version=2 -I "$APIROOT" -o "$WORK/gen/src" -h "$WORK/gen/include" "${AIDL_FILES[@]}"
mapfile -t GENERATED < <(find "$WORK/gen/src" -name '*.cpp' -type f | sort)
if file "$SYSIMG" | grep -q 'Android sparse image'; then
  simg2img "$SYSIMG" "$WORK/system.raw"
else
  cp "$SYSIMG" "$WORK/system.raw"
fi
for candidate in /lib64/libbinder_ndk.so /lib/libbinder_ndk.so /system/lib64/libbinder_ndk.so /system/lib/libbinder_ndk.so; do
  if debugfs -R "stat $candidate" "$WORK/system.raw" 2>/dev/null | grep -q 'Inode:'; then
    debugfs -R "dump $candidate $OUT/libbinder_ndk.so" "$WORK/system.raw" >/dev/null 2>&1
    break
  fi
done
[[ -s "$OUT/libbinder_ndk.so" ]] || { echo "Could not extract arm64 libbinder_ndk.so from Android system.img" >&2; exit 1; }
"$CLANG" --target=aarch64-linux-android35 -std=c++20 -O2 -fPIE -pie -Wall -Wextra -Werror -Wno-unused-parameter \
  -I "$WORK/gen/include" -I "$PLATFORM/optional/libbinder_ndk_cpp" -I "$PLATFORM/optional/libbinder_ndk_cpp/include" -I "$BINDER_INCLUDE" \
  -I "$ROOT/android/nfc-hal" "${GENERATED[@]}" "$ROOT/android/nfc-hal/PcscNfc.cpp" "$ROOT/android/nfc-hal/service.cpp" \
  -L "$OUT" -Wl,-rpath-link,"$OUT" -Wl,--no-undefined -Wl,-z,relro -Wl,-z,now \
  -lbinder_ndk -llog -ldl -static-libstdc++ -o "$OUT/android.hardware.nfc-service.pcsc"
file "$OUT/android.hardware.nfc-service.pcsc"
