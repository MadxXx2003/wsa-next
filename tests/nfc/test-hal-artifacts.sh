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

# Validate the AIDL open -> coreInitialized -> close contract in the emulated HAL.
hal_source = (root / "WsaNfc.cpp").read_text()
hal_header = (root / "WsaNfc.h").read_text()
nfc_config = (root / "libnfc-nci.conf").read_text()
product_config = (root.parent / "wsa_x86_64.mk").read_text()

def function_body(signature, next_signature):
    start = hal_source.index(signature)
    end = hal_source.index(next_signature, start)
    return hal_source[start:end]

core_init = function_body(
    "ndk::ScopedAStatus WsaNfc::coreInitialized()",
    "ndk::ScopedAStatus WsaNfc::factoryReset()")
close = function_body(
    "ndk::ScopedAStatus WsaNfc::close(NfcCloseType type)",
    "ndk::ScopedAStatus WsaNfc::coreInitialized()")
stop_session = function_body(
    "bool WsaNfc::StopSession(bool notifyClient)",
    "ndk::ScopedAStatus WsaNfc::open(")

assert "mLifecycleMutex" in core_init
assert "SendEvent(NfcEvent::POST_INIT_CPLT, NfcStatus::OK)" in core_init
assert "StopSession(" not in core_init
assert "StopSession(true)" in close
assert "CLOSE_CPLT" in stop_session
assert stop_session.index("SendEvent(NfcEvent::CLOSE_CPLT") < stop_session.index("mCallback.reset()")
open_body = function_body(
    "ndk::ScopedAStatus WsaNfc::open(",
    "ndk::ScopedAStatus WsaNfc::close(")
config = function_body(
    "ndk::ScopedAStatus WsaNfc::getConfig(",
    "ndk::ScopedAStatus WsaNfc::powerCycle(")
pre_discover = function_body(
    "ndk::ScopedAStatus WsaNfc::preDiscover(",
    "ndk::ScopedAStatus WsaNfc::setEnableVerboseLogging(")
commands = function_body(
    "void WsaNfc::HandleCommand(",
    "void WsaNfc::HandleData(")
nci_worker = function_body(
    "void WsaNfc::NciLoop()",
    "bool WsaNfc::StopSession(")
data_handler = function_body(
    "void WsaNfc::HandleData(",
    "void WsaNfc::ApduLoop()")
apdu_worker = function_body(
    "void WsaNfc::ApduLoop()",
    "ndk::ScopedAStatus WsaNfc::write(")
write_start = hal_source.index("ndk::ScopedAStatus WsaNfc::write(")
write_end = hal_source.index("\n}  // namespace aidl::android::hardware::nfc::wsa", write_start)
write_body = hal_source[write_start:write_end]

assert "alreadyOpened = mOpened" in open_body
assert "mCallback = clientCallback" in open_body
assert "SendEventAsync(clientCallback, NfcEvent::OPEN_CPLT" in open_body
assert "duplicateAttempt" not in open_body
assert "protocol18092Active = kUnsupported" in config
assert "discoveryListenBPrime = kUnsupported" in config
assert "nfaPollBailOutMode = true" in config
assert "NFA_MAX_EE_SUPPORTED=0x00" in nfc_config
assert "POLLING_TECH_MASK=0x01" in nfc_config
assert "P2P_LISTEN_TECH_MASK=0x00" in nfc_config
assert "HOST_LISTEN_TECH_MASK=0x00" in nfc_config
assert "UICC_LISTEN_TECH_MASK=0x00" in nfc_config
assert "NFA_MAX_EE_SUPPORTED=0x00" in nfc_config
assert "nfc/libnfc-nci.conf:$(TARGET_COPY_OUT_PRODUCT)/etc/libnfc-nci.conf" in product_config
assert "persist.nfc_cfg.config_file_name=libnfc-nci.conf" in product_config
assert "SendEvent(NfcEvent::PRE_DISCOVER_CPLT" not in pre_discover
assert "fromServiceSpecificError" in pre_discover
assert "PollReaderState()" not in commands
assert "mIsoDepPollMapped" not in hal_source
assert "IsIsoDepPollSelection(packet.payload)" in commands
assert "mTargetAnnounced.load()" in commands
assert "mTypeAPollEnabled = typeAPollRequested" in commands
assert "wasActivated = mActivated.exchange(false)" in commands
assert "case kRfSetListenModeRouting" in commands
assert "case kRfGetListenModeRouting" in commands
assert "case kRfT3tPolling" in commands
assert "kNfceeDiscover" in hal_source
assert "kAndroidGetCaps" in hal_source
assert "CoreResetResponse(resetConfig ? 0x01 : 0x00)" in commands
assert "mConfigParameters.find(id)" in commands
assert "length != found->second.size()" in commands
assert "{0x01, {0x01}}" in hal_header
assert "{0x08, {0x00}}" in hal_header
assert "id == 0x01" in commands
assert "packet.payload.size() != 4" in commands
assert "type > 0x03" in commands
assert "StatusResponse(kRfGroup, packet.opcode, 0xA0)" in commands
assert "type == 0x03" in commands
assert "HandleCommand(packet)" in nci_worker and "HandleData(packet)" in nci_worker
assert "mNciQueue.emplace_back(data)" in write_body
assert "HandleCommand(packet)" not in write_body and "HandleData(packet)" not in write_body
assert "mNciQueueCondition.notify_one()" in write_body
assert "mStopNci = true" in stop_session
assert data_handler.index("ConnectionCreditsNotification(packet.groupOrConnection, 1)") < data_handler.index("ReassemblyResult::Incomplete)")
assert "ExchangeApdu(apdu, response)" not in data_handler
assert "mApduQueue.emplace_back(std::move(apdu))" in data_handler
assert "ExchangeApdu(apdu, response)" in apdu_worker
assert "mStopApdu = true" in stop_session
print("[nfc-artifact-test] PASS: AIDL lifecycle, idempotent open, config sentinels and asynchronous NCI worker")

# Validate the SELinux source policy and the runtime injection path together.
device = root.parent
policy_dir = device / "sepolicy" / "system_ext" / "private"
domain_policy = (policy_dir / "hal_bluetooth_wsa.te").read_text()
service_contexts = (policy_dir / "service_contexts").read_text()
file_contexts = (policy_dir / "file_contexts").read_text()
assert "hal_server_domain(hal_bluetooth_wsa, hal_nfc)" in domain_policy
assert "binder_use(hal_bluetooth_wsa)" in domain_policy
assert "allow hal_bluetooth_wsa self:vsock_socket" in domain_policy
for permission in ("create", "bind", "listen", "accept", "read", "write"):
    assert permission in domain_policy
# Android 15 plat_service_contexts owns the NFC AIDL service label; do not add a duplicate.
service_entries = [line for line in service_contexts.splitlines()
                   if line.strip() and not line.lstrip().startswith("#")]
assert not any(line.split()[0] == "android.hardware.nfc.INfc/default"
               for line in service_entries)
assert r"android\.hardware\.nfc-service\.wsa" in file_contexts
assert "u:object_r:hal_bluetooth_wsa_exec:s0" in file_contexts

inject_script = device.parents[2] / "tools" / "inject-nfc-hal.sh"
inject_text = inject_script.read_text()
for required in ("system_ext_file_contexts", "system_ext_sepolicy.cil",
                 "hal_nfc_server", "hal_bluetooth_wsa"):
    assert required in inject_text
assert "system_ext_service_contexts" not in inject_text
print("[nfc-artifact-test] PASS: VINTF, features, init and SELinux policy wiring")
PY

pass "All Android NFC HAL artifact checks passed"
