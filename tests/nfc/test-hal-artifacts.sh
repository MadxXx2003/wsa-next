#!/usr/bin/env bash
# Validate the compiled Android NFC HAL before downloading/patching system_ext images.
set -euo pipefail

OUT=${1:?Usage: test-hal-artifacts.sh <hal-output-dir> <llvm-readelf>}
READELF=${2:?Usage: test-hal-artifacts.sh <hal-output-dir> <llvm-readelf>}
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
NFC_DIR="$ROOT/android/device/wsa/wsa_x86_64/nfc"

[[ -x "$READELF" ]] || { echo "llvm-readelf not found: $READELF" >&2; exit 2; }
command -v strings >/dev/null || { echo "strings is required." >&2; exit 2; }
command -v python3 >/dev/null || { echo "python3 is required." >&2; exit 2; }

fail() { echo "[nfc-artifact-test] FAIL: $*" >&2; exit 1; }
pass() { echo "[nfc-artifact-test] PASS: $*"; }

check_elf() {
    local arch=$1 expected_machine=$2 binary="$OUT/$1/android.hardware.nfc-service.wsa"
    [[ -s "$binary" ]] || fail "Missing or empty HAL binary: $binary"

    local header dynamic symbols
    header=$("$READELF" --file-header "$binary")
    dynamic=$("$READELF" --dynamic-table "$binary")
    symbols=$(strings "$binary")

    grep -q 'Class:.*ELF64' <<<"$header" || fail "$arch HAL is not ELF64"
    grep -q 'Type:.*DYN' <<<"$header" || fail "$arch HAL is not a position-independent executable (PIE)"
    grep -Fq "$expected_machine" <<<"$header" || fail "$arch HAL has unexpected ELF machine"

    grep -Fq 'Shared library: [libbinder_ndk.so]' <<<"$dynamic" ||
        fail "$arch HAL does not declare libbinder_ndk.so"
    grep -Fq 'Shared library: [liblog.so]' <<<"$dynamic" ||
        fail "$arch HAL does not declare liblog.so"
    ! grep -q 'TEXTREL' <<<"$dynamic" || fail "$arch HAL contains text relocations"

    grep -Fq 'android.hardware.nfc.INfc' <<<"$symbols" ||
        fail "$arch HAL is missing the NFC AIDL interface descriptor"
    grep -Fq '/default' <<<"$symbols" ||
        fail "$arch HAL is missing the default service instance suffix"

    pass "$arch ELF architecture, PIE, Binder dependencies and service descriptor"
}

check_elf x64 "Advanced Micro Devices X86-64"

python3 - "$NFC_DIR" <<'PY'
import pathlib
import sys
import xml.etree.ElementTree as ET

root = pathlib.Path(sys.argv[1])
manifest = ET.parse(root / "android.hardware.nfc-service.wsa.xml").getroot()
hal = manifest.find("./hal")
assert hal is not None and hal.findtext("name") == "android.hardware.nfc"
assert hal.findtext("version") == "2"
assert hal.findtext("fqname") == "INfc/default"

permissions = ET.parse(root / "android.hardware.nfc.xml").getroot()
features = {node.attrib.get("name") for node in permissions.findall("feature")}
assert {"android.hardware.nfc", "android.hardware.nfc.any"} <= features

rc = (root / "android.hardware.nfc-service.wsa.rc").read_text()
assert "service nfc-wsa /system_ext/bin/hw/android.hardware.nfc-service.wsa" in rc
print("[nfc-artifact-test] PASS: VINTF, NFC feature declarations and init service path")
PY

pass "All Android NFC HAL artifact checks passed"
