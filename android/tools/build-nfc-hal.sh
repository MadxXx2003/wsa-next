#!/usr/bin/env bash
# WSA-Next © 2026 Marek Wesołowski
# Build the Android 15 NFC AIDL HAL without syncing or building the AOSP tree.
#
# Required host tools: curl, tar, zstd, qemu-img, debugfs.
# Required Android SDK packages: build-tools;35.0.0, platforms;android-35, ndk;27.2.12479018.
# Usage: build-nfc-hal.sh [output-dir]
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SDK_ROOT=${ANDROID_HOME:-${ANDROID_SDK_ROOT:-}}
NDK_ROOT=${ANDROID_NDK_HOME:-}
OUT=${1:-"$ROOT/out/nfc-hal"}
AIDL_TAG=android-15.0.0_r36
AIDL_URL="https://android.googlesource.com/platform/hardware/interfaces/+archive/refs/tags/$AIDL_TAG/nfc/aidl.tar.gz"
BINDER_HEADERS_URL="https://android.googlesource.com/platform/frameworks/native/+archive/refs/tags/$AIDL_TAG/libs/binder/ndk/include_platform.tar.gz"
BUILD_TOOLS_VERSION=35.0.0
PLATFORM_VERSION=35

if [[ -z $SDK_ROOT || ! -d $SDK_ROOT ]]; then
    echo "ANDROID_HOME (or ANDROID_SDK_ROOT) must point to the Android SDK." >&2
    exit 2
fi
if [[ -z $NDK_ROOT ]]; then
    NDK_ROOT=$(find "$SDK_ROOT/ndk" -mindepth 1 -maxdepth 1 -type d 2>/dev/null | sort -V | tail -1)
fi
[[ -n $NDK_ROOT && -x $NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++ ]] || {
    echo "Android NDK for linux-x86_64 was not found." >&2
    exit 2
}
AIDL="$SDK_ROOT/build-tools/$BUILD_TOOLS_VERSION/aidl"
PLATFORM="$SDK_ROOT/platforms/android-$PLATFORM_VERSION"
[[ -x $AIDL ]] || { echo "AIDL compiler not found: $AIDL" >&2; exit 2; }
[[ -d $PLATFORM/optional/libbinder_ndk_cpp ]] || {
    echo "libbinder_ndk_cpp headers not found under $PLATFORM." >&2
    exit 2
}
for tool in curl tar zstd qemu-img debugfs; do
    command -v "$tool" >/dev/null || { echo "$tool is required." >&2; exit 2; }
done

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
mkdir -p "$OUT"
AIDL_ROOT="$WORK/aidl"
GEN="$WORK/generated"
BINDER_HEADERS="$WORK/binder-platform"
mkdir -p "$AIDL_ROOT" "$BINDER_HEADERS" "$GEN/src" "$GEN/include"

echo "[nfc-hal] Fetching the Android 15 NFC AIDL definitions ($AIDL_TAG)"
curl --fail --location --silent --show-error "$BINDER_HEADERS_URL" -o "$WORK/binder-platform.tar.gz"
tar -xzf "$WORK/binder-platform.tar.gz" -C "$BINDER_HEADERS"
BINDER_MANAGER=$(find "$BINDER_HEADERS" -path '*/android/binder_manager.h' -print -quit)
[[ -n $BINDER_MANAGER ]] || { echo "Android binder platform headers are missing." >&2; exit 1; }
BINDER_INCLUDE=${BINDER_MANAGER%/android/binder_manager.h}
curl --fail --location --silent --show-error "$AIDL_URL" -o "$WORK/nfc-aidl.tar.gz"
tar -xzf "$WORK/nfc-aidl.tar.gz" -C "$AIDL_ROOT"
AIDL_INFC=$(find "$AIDL_ROOT" -path '*/aidl_api/android.hardware.nfc/current/android/hardware/nfc/INfc.aidl' -print -quit)
[[ -n $AIDL_INFC ]] || {
    echo "The current Android 15 NFC AIDL interface was not found in the archive." >&2
    tar -tzf "$WORK/nfc-aidl.tar.gz" | grep -E 'INfc\\.aidl$|aidl_api' | head -40 >&2 || true
    exit 1
}
AIDL_API=${AIDL_INFC%/android/hardware/nfc/INfc.aidl}
mapfile -t AIDL_FILES < <(find "$AIDL_API/android/hardware/nfc" -maxdepth 1 -name '*.aidl' -type f | sort)
"$AIDL" --lang=ndk --structured --stability=vintf --version=2 -I "$AIDL_API" \
    -o "$GEN/src/" -h "$GEN/include/" "${AIDL_FILES[@]}"
mapfile -t GENERATED < <(find "$GEN/src" -name '*.cpp' -type f | sort)
[[ ${#GENERATED[@]} -gt 0 ]] || { echo "AIDL compiler generated no C++ sources." >&2; exit 1; }

extract_binder_ndk() {
    local release=$1 arch=$2 vhdx="$WORK/$arch-system.vhdx" raw="$WORK/$arch-system.raw"
    local library="$OUT/$arch/libbinder_ndk.so"
    mkdir -p "$OUT/$arch"
    echo "[nfc-hal] Downloading the matching $arch Android system image ($release)"
    curl --fail --location --silent --show-error \
        "https://github.com/wesmar/wsa-next/releases/download/$release/system.vhdx.zst" \
        -o "$WORK/$arch-system.vhdx.zst"
    zstd -q -d --long=31 -f "$WORK/$arch-system.vhdx.zst" -o "$vhdx"
    qemu-img convert -q -f vhdx -O raw "$vhdx" "$raw"

    local image_path
    for image_path in /lib64/libbinder_ndk.so /lib/libbinder_ndk.so \
        /system/lib64/libbinder_ndk.so /system/lib/libbinder_ndk.so \
        /system_ext/lib64/libbinder_ndk.so /system_ext/lib/libbinder_ndk.so; do
        if debugfs -R "stat $image_path" "$raw" 2>/dev/null | grep -q 'Inode:'; then
            debugfs -R "dump $image_path $library" "$raw" >/dev/null 2>&1
            break
        fi
    done
    [[ -s $library ]] || {
        echo "Could not extract libbinder_ndk.so from the $arch system image. Root entries:" >&2
        debugfs -R "ls -l /" "$raw" 2>/dev/null >&2 || true
        exit 1
    }
    rm -f "$vhdx" "$raw" "$WORK/$arch-system.vhdx.zst"
}

build_one() {
    local arch=$1 triple=$2 release=$3
    local libdir="$OUT/$arch"
    local compiler="$NDK_ROOT/toolchains/llvm/prebuilt/linux-x86_64/bin/clang++"
    local binary="$OUT/$arch/android.hardware.nfc-service.wsa"

    extract_binder_ndk "$release" "$arch"
    echo "[nfc-hal] Compiling NFC HAL for $arch"
    "$compiler" --target="$triple" -std=c++20 -O2 -fPIE -pie \
        -Wall -Wextra -Werror -Wno-unused-parameter \
        -I "$GEN/include" \
        -I "$PLATFORM/optional/libbinder_ndk_cpp" \
        -I "$PLATFORM/optional/libbinder_ndk_cpp/include" \
        -I "$BINDER_INCLUDE" \
        -I "$ROOT/android/device/wsa/wsa_x86_64/nfc" \
        "${GENERATED[@]}" \
        "$ROOT/android/device/wsa/wsa_x86_64/nfc/WsaNfc.cpp" \
        "$ROOT/android/device/wsa/wsa_x86_64/nfc/service.cpp" \
        -L "$libdir" -Wl,-rpath-link,"$libdir" \
        -Wl,--no-undefined -Wl,-z,relro -Wl,-z,now \
        -lbinder_ndk -llog -ldl -static-libstdc++ \
        -o "$binary"
    file "$binary"

    # Keep the complete standalone injection payload together. The artifact consumer
    # does not have the AOSP source checkout, so ship the init/VINTF/feature sidecars
    # beside the compiled service binary.
    cp "$ROOT/android/device/wsa/wsa_x86_64/nfc/android.hardware.nfc-service.wsa.rc" "$libdir/"
    cp "$ROOT/android/device/wsa/wsa_x86_64/nfc/android.hardware.nfc-service.wsa.xml" "$libdir/"
    cp "$ROOT/android/device/wsa/wsa_x86_64/nfc/android.hardware.nfc.xml" "$libdir/"
}

build_one x64 x86_64-linux-android35 components
echo "[nfc-hal] Built x64 NFC HAL service in $OUT"
