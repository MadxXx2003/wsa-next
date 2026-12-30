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
  fi
  exit "$rc"
}
trap cleanup EXIT INT TERM

[[ -n "$ANDROID_TOP" && -f "$ANDROID_TOP/build/envsetup.sh" ]] || fail "Set ANDROID_BUILD_TOP to the Android 12L source tree."
ANDROID_TOP=$(cd "$ANDROID_TOP" && pwd)
NFC_DIR="$ANDROID_TOP/system/nfc"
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

# Lineage 19.1 envsetup.sh calls roomservice.py for every lunch product.
# The real vendor/lineage shell overlay is synced and must remain intact because
# it defines fixup_common_out_dir(), which lunch invokes. Only disable the
# roomservice network auto-fetch for this local product.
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
[[ -s "$ARTIFACT_DIR/soong-overlays-applied.txt" ]] || fail "Curated Soong overlays were not applied before graph generation."
sha256sum "$ROOT/android/nfc-native/soong-overlays/manifest.json" "$ROOT/android/nfc-native/apply-soong-overlays.py" "$ROOT/android/nfc-native/prune-soong-to-target.py" > "$ARTIFACT_DIR/soong-overlays.sha256"
find "$ROOT/android/nfc-native/soong-overlays/files" -type f -print0 | sort -z | xargs -0 sha256sum >> "$ARTIFACT_DIR/soong-overlays.sha256"

# Ask the pinned Android 12L Soong implementation for its own module graph.
# Missing dependencies are tolerated only during this discovery pass: they
# are not fabricated or accepted by the real build. The pruner retains the
# complete transitive closure rooted at libnfc-nci and removes all other
# named module declarations in one pass, preserving module-type definitions
# and package/license metadata.
echo "== Generate Soong module graph and prune to libnfc-nci dependency closure =="
(
  cd "$ANDROID_TOP"
  set +u
  # shellcheck disable=SC1091
  source build/envsetup.sh
  lunch "$PRODUCT"
  set -o pipefail
  graph_json="$ARTIFACT_DIR/soong-module-graph.json"
  rm -f "$graph_json"
  export SOONG_DUMP_JSON_MODULE_GRAPH="$graph_json"
  export ALLOW_MISSING_DEPENDENCIES=true
  graph_log="$ARTIFACT_DIR/soong-module-graph-generation.log"
  # Android 12L Soong can successfully write the requested graph and then
  # return 1 because its optional metrics protobuf was never created. Do not
  # let set -e skip the pruner in that case: validate the JSON itself below.
  set +e
  m -j"$JOBS" json-module-graph > "$graph_log" 2>&1
  graph_gen_rc=$?
  set -e
  cat "$graph_log"
  unset ALLOW_MISSING_DEPENDENCIES
  unset SOONG_DUMP_JSON_MODULE_GRAPH
  [[ -s "$graph_json" ]] || fail "Soong did not produce its JSON module graph (exit $graph_gen_rc)."
  python3 - "$graph_json" <<'PY'
import json, pathlib, sys
path = pathlib.Path(sys.argv[1])
try:
    data = json.loads(path.read_text(encoding="utf-8"))
except Exception as exc:
    raise SystemExit(f"ERROR: Soong graph output is not valid JSON: {exc}")
if not isinstance(data, list) or not data or not all(
    isinstance(m, dict) and isinstance(m.get("Name"), str) for m in data
):
    raise SystemExit("ERROR: Soong graph JSON has no valid module-node list.")
print(f"Validated {len(data)} Soong graph variants ({path.stat().st_size} bytes).")
PY
  if [[ "$graph_gen_rc" != 0 ]]; then
    echo "WARNING: json-module-graph exited $graph_gen_rc after writing valid JSON; continuing with the graph." >&2
  fi
  python3 "$ROOT/android/nfc-native/prune-soong-to-target.py" \
    --top "$ANDROID_TOP" \
    --graph "$graph_json" \
    --target libnfc-nci \
    --report "$ARTIFACT_DIR/soong-target-prune-report.txt"
  sha256sum "$graph_json" "$ARTIFACT_DIR/soong-target-prune-report.txt" > "$ARTIFACT_DIR/soong-target-prune.sha256"
  set -o pipefail
  : > "$ARTIFACT_DIR/soong-graph-preflight.log"
  graph_ok=0
  fallback_passes=${NFC_DIAGNOSTIC_FALLBACK_PASSES:-5}
  for pass in $(seq 1 "$fallback_passes"); do
    pass_log="$ARTIFACT_DIR/soong-graph-preflight-pass-$pass.log"
    echo "== Strict Soong validation pass $pass/$fallback_passes =="
    # Avoid a tee pipeline here: capture m's exit status directly so a
    # failed Soong graph always reaches the diagnostic classifier below.
    set +e
    unset ALLOW_MISSING_DEPENDENCIES
    m -j"$JOBS" nothing > "$pass_log" 2>&1
    graph_rc=$?
    set -e
    cat "$pass_log"
    cat "$pass_log" >> "$ARTIFACT_DIR/soong-graph-preflight.log"
    if [[ "$graph_rc" == 0 ]]; then
      graph_ok=1
      echo "Soong graph generated successfully on pass $pass."
      break
    fi
    set +e
    python3 - "$ANDROID_TOP" "$pass_log" <<'PY'
import pathlib, re, sys

top = pathlib.Path(sys.argv[1]).resolve()
log = pathlib.Path(sys.argv[2]).read_text(encoding="utf-8", errors="replace")
undefined_diagnostics = re.findall(
    r'^error: (.+?/Android\.bp):(\d+):\d+: "([^"]+)" depends on undefined module "([^"]+)"',
    log,
    re.M,
)
# These errors come from unrelated Java prebuilts that require the full SDK.
# Capture them only to remove exact non-target modules from this NFC-only graph.
source_sdk_diagnostics = re.findall(
    r'^error: (.+?/Android\.bp):(\d+):\d+: module "([^"]+)" variant "[^"]+": (source path "[^"]+" does not exist|sdk_version: invalid sdk version "[^"]+".*)$',
    log,
    re.M,
)
diagnostics = list(undefined_diagnostics)
seen_source_sdk = set()
for rel, line, owner, reason in source_sdk_diagnostics:
    key = (rel, owner)
    if key in seen_source_sdk:
        continue
    seen_source_sdk.add(key)
    diagnostics.append((rel, line, owner, reason))
# Disabling a Java backend can expose a second-order error in another AIDL
# interface that imports it. Disable only the dependent interface's Java
# backend as well; cpp/ndk remain untouched.
backend_errors = re.findall(
    r'^error: (.+?/Android\.bp):(\d+):\d+: module "([^"]+)": backend\.java\.enabled: '
    r'Java backend not enabled in the imported AIDL interface "([^"]+)"',
    log,
    re.M,
)
rust_backend_errors = re.findall(
    r'^error: (.+?/Android\.bp):(\d+):\d+: module "([^"]+)": backend\.rust\.enabled: '
    r'Rust backend not enabled in the imported AIDL interface "([^"]+)"',
    log,
    re.M,
)
diagnostics.extend((rel, line, owner + "-java", "disabled imported AIDL Java backend")
                   for rel, line, owner, imported in backend_errors)
diagnostics.extend((rel, line, owner + "-rust", "disabled imported AIDL Rust backend")
                   for rel, line, owner, imported in rust_backend_errors)
dependent_backend_candidates = {(rel, int(line)) for rel, line, owner, imported in backend_errors}
dependent_rust_backend_candidates = {(rel, int(line)) for rel, line, owner, imported in rust_backend_errors}
print(
    f"Soong diagnostic classifier: found {len(undefined_diagnostics)} undefined-module errors, "
    f"{len(source_sdk_diagnostics)} missing-source/SDK errors, "
    f"{len(backend_errors)} dependent-AIDL Java-backend errors, and "
    f"{len(rust_backend_errors)} dependent-AIDL Rust-backend errors.",
    flush=True,
)
if not diagnostics:
    print("No classifiable undefined-module or dependent-AIDL diagnostics; stopping without modifying source.", flush=True)
    raise SystemExit(2)

def matching_brace(source, opening):
    depth = 0
    i = opening
    state = "code"
    while i < len(source):
        ch = source[i]
        nxt = source[i + 1] if i + 1 < len(source) else ""
        if state == "string":
            if ch == "\\":
                i += 2
                continue
            if ch == '"':
                state = "code"
        elif state == "line_comment":
            if ch == "\n":
                state = "code"
        elif state == "block_comment":
            if ch == "*" and nxt == "/":
                state = "code"
                i += 2
                continue
        else:
            if ch == '"':
                state = "string"
            elif ch == "/" and nxt == "/":
                state = "line_comment"
                i += 2
                continue
            elif ch == "/" and nxt == "*":
                state = "block_comment"
                i += 2
                continue
            elif ch == "{":
                depth += 1
            elif ch == "}":
                depth -= 1
                if depth == 0:
                    return i + 1
        i += 1
    raise ValueError("unbalanced braces")

def block_at(source, line_no, rel):
    lines = source.splitlines(keepends=True)
    if line_no < 1 or line_no > len(lines):
        raise ValueError(f"diagnostic line outside {rel}: {line_no}")
    offsets = []
    cursor = 0
    for item in lines:
        offsets.append(cursor)
        cursor += len(item)
    diagnostic_offset = offsets[line_no - 1]

    # Soong reports the property line that references an unsupported imported
    # backend, not necessarily the opening line of the owning aidl_interface.
    # Walk backwards to the nearest enclosing top-level module declaration.
    for candidate_line in range(line_no - 1, -1, -1):
        candidate = lines[candidate_line].rstrip("\r\n")
        header = re.fullmatch(r"\s*([A-Za-z0-9_]+)\s*\{\s*(?://.*)?", candidate)
        if not header:
            continue
        opening = offsets[candidate_line] + candidate.index("{")
        end = matching_brace(source, opening)
        if end > diagnostic_offset:
            module_type = header.group(1)
            return offsets[candidate_line], opening, end, module_type, source[offsets[candidate_line]:end]

    raise ValueError(
        f"could not find enclosing module declaration for diagnostic at {rel}:{line_no}"
    )

# Exact non-target modules whose global Soong declarations are parsed but
# which cannot be reached from the isolated libnfc-nci product. Keep this
# allowlist path+name scoped; do not generalize to arbitrary production modules.
explicit_non_target = {
    # ICU4J and ICU Android Java API-stub modules are outside the native libnfc-nci graph.
    # Keep external/icu/icu4c Android.bp intact: it defines libicuuc/libicui18n.
    ("external/icu/tools/testing/test_harness/Android.bp", "ICU4CTestRunner"),
    ("external/icu/icu4j/Android.bp", "icu4j_calendar_astronomer"),
    # Android/host ICU4J Java artifacts pull in full platform SDK stubs; native NFC uses ICU4C only.
    ("external/icu/icu4j/Android.bp", "icu4j"),
    ("external/icu/icu4j/Android.bp", "icu4j-icutzdata-jarjar"),
    # ICU source-generation helper is unrelated and depends on omitted host Java prebuilts.
    ("external/icu/tools/srcgen/currysrc/Android.bp", "currysrc"),
    ("external/icu/android_icu4j/Android.bp", "i18n.module.public.api.stubs.source"),
    ("external/icu/android_icu4j/Android.bp", "i18n.module.public.api.stubs"),
    ("external/icu/android_icu4j/Android.bp", "stable.i18n.module.platform.api.stubs.source"),
    ("external/icu/android_icu4j/Android.bp", "stable.i18n.module.platform.api.stubs"),
    ("external/icu/android_icu4j/Android.bp", "i18n.module.intra.core.api.stubs.source"),
    ("external/icu/android_icu4j/Android.bp", "i18n.module.intra.core.api.stubs"),
    ("external/icu/android_icu4j/Android.bp", "legacy.i18n.module.platform.api.stubs.source"),
    ("external/icu/android_icu4j/Android.bp", "legacy.i18n.module.platform.api.stubs"),
    ("external/icu/android_icu4j/Android.bp", "timezone-host"),
    ("external/icu/android_icu4j/Android.bp", "core-repackaged-icu4j"),
    ("system/core/healthd/Android.bp", "charger_sysprop_public"),
    ("system/core/init/sysprop/Android.bp", "com.android.sysprop.init_public"),
    ("build/make/tools/signapk/Android.bp", "signapk"),
    ("build/make/tools/signtos/Android.bp", "signtos"),
    ("build/make/tools/apicheck/Android.bp", "apicheck"),
    ("system/tools/xsdc/Android.bp", "xsdc"),
    # Header aggregation for OMX/media plugins is unrelated to libnfc-nci.
    ("frameworks/native/headers/Android.bp", "media_plugin_headers"),
    ("packages/modules/StatsD/framework/Android.bp", "framework-statsd"),
    ("packages/modules/StatsD/framework/Android.bp", "statslog-statsd"),
    ("packages/modules/StatsD/statsd/tools/localtools/Android.bp", "statsd_localdrive"),
    ("packages/modules/StatsD/statsd/tools/localtools/Android.bp", "statsd_testdrive_lib"),
    ("packages/modules/StatsD/statsd/tools/localtools/Android.bp", "statsd_testdrive"),
    ("system/logging/rust/Android.bp", "liblogger"),
    ("external/protobuf/Android.bp", "libprotobuf-python"),
    # Optional AVB Firmware Transparency Log Python tooling is outside libfs_avb.
    ("external/avb/Android.bp", "aftl_proto"),
    ("external/avb/Android.bp", "aftltool"),
    ("external/protobuf/Android.bp", "libcore_private.stubs"),
    ("external/libchrome/Android.bp", "android.mojo"),
    ("build/soong/scripts/hiddenapi/Android.bp", "verify_overlaps"),
    ("build/soong/scripts/hiddenapi/Android.bp", "merge_csv"),
    ("build/soong/scripts/hiddenapi/Android.bp", "generate_hiddenapi_lists"),
    ("build/soong/bloaty/Android.bp", "bloaty_merger"),
    ("build/make/tools/releasetools/Android.bp", "ota_metadata_proto"),
    ("build/make/tools/releasetools/Android.bp", "releasetools_add_img_to_target_files"),
    ("frameworks/proto_logging/stats/enums/stats/textclassifier/Android.bp", "textclassifierprotoslite"),
    ("frameworks/proto_logging/stats/enums/stats/connectivity/Android.bp", "networkstackprotos"),
    ("frameworks/proto_logging/stats/enums/stats/connectivity/Android.bp", "tetheringprotos"),
    ("frameworks/proto_logging/stats/enums/stats/style/Android.bp", "styleprotoslite"),
    ("frameworks/proto_logging/stats/enums/stats/launcher/Android.bp", "launcherprotoslite"),
    ("frameworks/proto_logging/stats/enums/stats/dnsresolver/Android.bp", "dnsresolverprotosnano"),
    ("frameworks/proto_logging/stats/enums/server/connectivity/Android.bp", "datastallprotosnano"),
    ("frameworks/proto_logging/stats/enums/stats/devicepolicy/Android.bp", "devicepolicyprotosnano"),
    ("frameworks/proto_logging/stats/enums/stats/launcher/Android.bp", "launcherprotosnano"),
    ("packages/modules/StatsD/statsd/Android.bp", "statsdprotonano"),
    ("build/make/tools/releasetools/Android.bp", "ota_metadata_proto_java"),
    # Image/OTA packaging host tools are outside the NFC-only product graph.
    ("build/make/tools/releasetools/Android.bp", "add_img_to_target_files"),
    ("build/make/tools/releasetools/Android.bp", "merge_target_files"),
    ("build/soong/scripts/Android.bp", "conv_linker_config"),
    ("packages/modules/StatsD/statsd/Android.bp", "statsdprotolite"),
    ("build/soong/linkerconfig/proto/Android.bp", "linker_config_proto"),
    ("system/bt/gd/rust/common/Android.bp", "libbt_common"),
    ("system/bt/gd/rust/gddi/Android.bp", "libgddi_macros"),
    ("system/bt/gd/rust/hci/Android.bp", "libbt_hci_custom_types"),
    ("build/make/tools/releasetools/Android.bp", "releasetools_ota_from_target_files"),
    ("build/make/tools/releasetools/Android.bp", "releasetools_apex_utils"),
    ("build/make/tools/releasetools/Android.bp", "releasetools_add_img_to_target_files"),
    ("external/protobuf/Android.bp", "libprotobuf-java-util-full"),
    ("external/protobuf/Android.bp", "libprotobuf-java-nano"),
    ("external/protobuf/Android.bp", "libprotobuf-java-micro"),
    ("external/protobuf/Android.bp", "libprotobuf-java-lite"),
    ("external/protobuf/Android.bp", "host-libprotobuf-java-lite"),
    ("external/protobuf/Android.bp", "host-libprotobuf-java-nano"),
    ("external/protobuf/Android.bp", "host-libprotobuf-java-micro"),
    ("system/bt/gd/proto/Android.bp", "bluetooth-protos-lite"),
    ("frameworks/native/services/surfaceflinger/layerproto/Android.bp", "layersprotosnano"),
    ("frameworks/native/services/surfaceflinger/TimeStats/timestatsproto/Android.bp", "timestats-proto"),
    # Host-side Bluetooth facade protobuf is not part of the NFC target.
    ("system/bt/gd/Android.bp", "libbt_facade_proto"),
    # Host-side Bluetooth gRPC/Tokio facade helpers are unrelated to NFC.
    ("system/bt/gd/rust/facade/Android.bp", "libbt_facade_helpers"),
    # Bluetooth facade aggregation library is outside the isolated NFC product graph.
    ("system/bt/gd/rust/facade/Android.bp", "libbluetooth_with_facades"),
    # Bluetooth facade command-line host binary is outside the NFC product graph.
    ("system/bt/gd/rust/facade/Android.bp", "bluetooth_with_facades"),
    # Bluetooth Rust HAL facade is outside the isolated NFC product graph.
    ("system/bt/gd/rust/hal/Android.bp", "libbt_hal"),
    # Bluetooth GD HCI Rust library is outside the isolated NFC product graph.
    ("system/bt/gd/rust/hci/Android.bp", "libbt_hci"),
    # Bluetooth GD main/link Rust libraries are outside the isolated NFC product graph.
    ("system/bt/gd/rust/main/Android.bp", "libbt_main"),
    ("system/bt/gd/rust/link/Android.bp", "libbt_link"),
    # These benchmark/test modules are parsed globally but are not in the NFC product graph.
    ("bionic/benchmarks/spawn/Android.bp", "bionic-spawn-benchmarks"),
    ("system/media/audio_utils/benchmarks/Android.bp", "biquad_filter_benchmark"),
    ("system/media/audio_utils/benchmarks/Android.bp", "channelmix_benchmark"),
    ("system/media/audio_utils/benchmarks/Android.bp", "primitives_benchmark"),
    ("system/media/audio_utils/benchmarks/Android.bp", "statistics_benchmark"),
    ("bionic/tests/Android.bp", "libBionicTests"),
    # Unrelated system services and filesystem/OTA utilities are not NFC dependencies.
    ("system/core/fs_mgr/libsnapshot/Android.bp", "libsnapshot_cow"),
    # Host-only dynamic-partition OTA conversion utilities are not built for NFC.
    ("system/core/fs_mgr/libsnapshot/Android.bp", "make_cow_from_ab_ota"),
    ("system/core/fs_mgr/libsnapshot/Android.bp", "estimate_cow_from_nonab_ota"),
    ("system/logging/logd/Android.bp", "liblogd"),
    ("system/unwinding/libunwindstack/Android.bp", "libunwindstack"),
    ("system/unwinding/libunwindstack/Android.bp", "libunwindstack_no_dex"),
    # Test-only helper depends on the excluded production unwinder library.
    ("system/unwinding/libunwindstack/Android.bp", "libunwindstack_local"),
    ("build/make/tools/zipalign/Android.bp", "libzipalign"),
    ("build/make/tools/fs_config/Android.bp", "fs_config"),
    ("system/core/fs_mgr/liblp/Android.bp", "liblp"),
    ("system/bt/gd/rust/shim/Android.bp", "libbt_callbacks_cxx"),
    # Bluetooth Rust shim and its C++ interop consumer are outside the NFC product graph.
    ("system/bt/gd/rust/shim/Android.bp", "libbt_shim_ffi"),
    ("system/bt/gd/rust/shim/Android.bp", "libbluetooth_rust_interop"),
    # Host-side packaging, diagnostics, unwinding tools, and fuzzers are outside NFC.
    ("build/make/tools/zipalign/Android.bp", "zipalign"),
    ("system/core/fs_mgr/libsnapshot/Android.bp", "inspect_cow"),
    ("system/unwinding/libunwindstack/Android.bp", "unwind"),
    ("system/unwinding/libunwindstack/Android.bp", "unwind_info"),
    ("system/unwinding/libunwindstack/Android.bp", "unwind_symbols"),
    ("system/unwinding/libunwindstack/Android.bp", "unwind_for_offline"),
    ("system/unwinding/libunwindstack/Android.bp", "unwind_reg_info"),
    ("system/unwinding/libunwindstack/Android.bp", "unwind_benchmarks"),
    ("system/unwinding/libunwindstack/Android.bp", "libunwindstack_fuzz_unwinder"),
    ("system/logging/logd/fuzz/Android.bp", "serialized_log_buffer_fuzzer"),
    ("system/logging/logd/fuzz/Android.bp", "log_buffer_log_fuzzer"),
    ("system/logging/logd/Android.bp", "replay_messages"),
    # Keep Android libbacktrace; disable only its unrelated Linux host variant.
    ("system/unwinding/libbacktrace/Android.bp", "libbacktrace"),
    ("system/core/init/Android.bp", "host_init_verifier"),
    # Bionic benchmarks and test libraries are not part of the NFC target.
    ("bionic/benchmarks/Android.bp", "bionic-benchmarks-glibc"),
    ("bionic/benchmarks/spawn/Android.bp", "libbionic_spawn_benchmark"),
    ("bionic/tests/Android.bp", "libBionicStandardTests"),
    # Host policy tooling is unrelated to the NFC target.
    ("system/sepolicy/tests/Android.bp", "libsepolwrap"),
    ("system/core/property_service/property_info_checker/Android.bp", "property_info_checker"),
    ("system/bt/gd/Android.bp", "libbt_packets"),
    ("system/bt/gd/rust/gddi/Android.bp", "libgddi"),
    ("system/bt/gd/Android.bp", "bluetooth_packets_python3"),
    ("system/bt/gd/dumpsys/bundler/Android.bp", "bluetooth_flatbuffer_bundler"),
    ("bionic/tests/Android.bp", "libBionicCtsGtestMain"),
    ("build/make/tools/releasetools/Android.bp", "img_from_target_files"),
    ("build/make/tools/releasetools/Android.bp", "sign_target_files_apks"),
    ("build/make/tools/releasetools/Android.bp", "check_partition_sizes"),
    ("build/make/tools/releasetools/Android.bp", "validate_target_files"),
    ("build/make/tools/releasetools/Android.bp", "find_shareduid_violation"),
    ("build/make/tools/releasetools/Android.bp", "ota_from_target_files"),
    ("build/make/tools/releasetools/Android.bp", "sign_apex"),
    ("build/make/tools/releasetools/Android.bp", "make_recovery_patch"),
    ("build/make/tools/releasetools/Android.bp", "check_target_files_vintf"),
    ("build/make/tools/releasetools/Android.bp", "check_target_files_signatures"),
    ("build/make/tools/releasetools/Android.bp", "verity_utils"),
    ("build/make/tools/releasetools/Android.bp", "build_image"),
    ("build/make/tools/releasetools/Android.bp", "ota_package_parser"),
    ("build/make/tools/releasetools/Android.bp", "sparse_img"),
    ("build/make/tools/releasetools/Android.bp", "merge_builds"),
    ("build/make/tools/releasetools/Android.bp", "build_super_image"),
    ("build/make/tools/releasetools/Android.bp", "check_ota_package_signature"),
    ("system/sepolicy/tests/Android.bp", "combine_maps"),
    ("system/sepolicy/tests/Android.bp", "searchpolicy"),
    ("system/sepolicy/tests/Android.bp", "fc_sort"),
    ("system/core/libsparse/Android.bp", "simg_dump.py"),
    ("system/sepolicy/tools/Android.bp", "sepolicy-check"),
    ("system/sepolicy/tools/Android.bp", "checkseapp"),
    ("system/sepolicy/tools/Android.bp", "version_policy"),
    ("system/sepolicy/tools/Android.bp", "checkfc"),
    ("system/sepolicy/tools/sepolicy-analyze/Android.bp", "sepolicy-analyze"),
}
explicit_owner_prefixes = {
    ("hardware/interfaces/automotive/evs/1.1/Android.bp", "android.hardware.automotive.evs@1.1"),
}
explicit_owner_aliases = {
    ("system/core/init/sysprop/Android.bp", "com.android.sysprop.init_public"): "com.android.sysprop.init",
    ("system/core/healthd/Android.bp", "charger_sysprop_public"): "charger_sysprop",
    ("frameworks/native/libs/gui/sysprop/Android.bp", "LibGuiProperties_public"): "LibGuiProperties",
    ("frameworks/native/services/surfaceflinger/sysprop/Android.bp", "SurfaceFlingerProperties_public"): "SurfaceFlingerProperties",
    ("frameworks/native/services/inputflinger/sysprop/Android.bp", "InputFlingerProperties_public"): "InputFlingerProperties",
}


candidates = {}
unsafe = []
for rel, line, owner, missing in diagnostics:
    low = owner.lower()
    normalized_rel = rel.removeprefix("./")
    explicit = (
        (normalized_rel, owner) in explicit_non_target
        or (normalized_rel, owner) in explicit_owner_aliases
        or normalized_rel.startswith("frameworks/native/opengl/tests/")
        or normalized_rel.startswith("packages/modules/StatsD/tests/")
        or any(normalized_rel == path and owner.startswith(prefix)
               for path, prefix in explicit_owner_prefixes)
        or (normalized_rel == "packages/modules/StatsD/framework/Android.bp"
            and owner.startswith("framework-statsd."))
        or (normalized_rel == "external/protobuf/Android.bp"
            and owner.startswith("libcore_private."))
    )
    aidl_java = re.search(r"-java(?:-shallow|-constants)?$", owner) is not None
    aidl_rust = owner.endswith("-rust")
    docs = owner.endswith(".docs")
    overlay = owner.endswith("Overlay")
    test = re.search(r"(^|[._-])tests?([._-]|[0-9]|$)", low) is not None or low.endswith("test")
    if aidl_java or aidl_rust or docs or overlay or test or explicit:
        candidates.setdefault((rel, int(line)), set()).add(owner)
    else:
        unsafe.append((rel, line, owner, missing))

if unsafe:
    print("Unclassified errors (left untouched):", flush=True)
    for item in unsafe[:30]:
        print("  " + ":".join(map(str, item)), flush=True)
if not candidates:
    print("No unrelated Java/docs/test/overlay declarations can be handled safely.", flush=True)
    raise SystemExit(2)

changed = 0
for (rel, line_no), owners in sorted(candidates.items(), key=lambda x: (x[0][0], -x[0][1])):
    path = (top / rel).resolve()
    if top not in path.parents or not path.is_file():
        raise SystemExit(f"Refusing path outside source tree or missing file: {rel}")
    source = path.read_text(encoding="utf-8")
    start, opening, end, module_type, block = block_at(source, line_no, rel)
    name_match = re.search(r'\bname\s*:\s*"([^"]+)"', block)
    if not name_match:
        raise SystemExit(f"Refusing unnamed declaration at {rel}:{line_no}")
    module_name = name_match.group(1)
    normalized_rel = rel.removeprefix("./")

    if module_type == "hidl_interface" and all(
        re.search(r"-java(?:-shallow|-constants)?$", x) for x in owners
    ):
        # HIDL interfaces generate separate Java and Java-constants variants.
        # This NFC-only product consumes the native interfaces, not these Java
        # wrappers, so disable only those generators and preserve C++/NDK output.
        replacement_block = block
        for prop in ("gen_java", "gen_java_constants"):
            prop_match = re.search(r"\b" + prop + r"\s*:\s*(true|false)\b", replacement_block)
            if prop_match:
                if prop_match.group(1) == "true":
                    replacement_block = (
                        replacement_block[:prop_match.start(1)] + "false"
                        + replacement_block[prop_match.end(1):]
                    )
            else:
                close = replacement_block.rfind("}")
                if close < 0:
                    raise SystemExit(f"Cannot locate end of HIDL interface {module_name}")
                replacement_block = replacement_block[:close] + f"    {prop}: false,\n" + replacement_block[close:]
        source = source[:start] + replacement_block + source[end:]
        path.write_text(source, encoding="utf-8")
        changed += 1
        print(f"Disabled HIDL Java generators for {module_name} at {rel}:{line_no}; native interface retained.", flush=True)
    elif module_type == "aidl_interface" and (
        all(x.endswith("-rust") for x in owners)
        or (rel, line_no) in dependent_rust_backend_candidates
    ):
        # Rust AIDL output is not consumed by the NFC native library. Disable
        # only this backend when its independent Rust toolchain dependencies
        # are outside the minimal source closure; keep cpp/ndk intact.
        expected = re.escape(module_name) + r"(?:-V[0-9]+)?-rust"
        if (rel, line_no) not in dependent_rust_backend_candidates and not all(re.fullmatch(expected, x) for x in owners):
            raise SystemExit(f"AIDL Rust owner does not match {module_name}: {sorted(owners)}")
        backend_match = re.search(r'\bbackend\s*:\s*\{', block)
        if not backend_match:
            close = block.rfind("}")
            if close < 0:
                raise SystemExit(f"Cannot locate end of AIDL interface {module_name}")
            replacement_block = (
                block[:close]
                + '    backend: {\n        rust: { enabled: false, },\n    },\n'
                + block[close:]
            )
        else:
            backend_open = backend_match.end() - 1
            backend_end = matching_brace(block, backend_open)
            backend = block[backend_open:backend_end]
            rust_match = re.search(r'\brust\s*:\s*\{', backend)
            if not rust_match:
                backend_replacement = backend[:1] + '\n        rust: { enabled: false, },' + backend[1:]
            else:
                rust_open = backend_open + rust_match.end() - 1
                rust_end = matching_brace(block, rust_open)
                rust_block = block[rust_open:rust_end]
                enabled_match = re.search(r'\benabled\s*:\s*(true|false)\b', rust_block)
                if enabled_match and enabled_match.group(1) == "false":
                    backend_replacement = backend
                elif enabled_match:
                    rust_replacement = rust_block[:enabled_match.start(1)] + "false" + rust_block[enabled_match.end(1):]
                    backend_replacement = backend[:rust_open - backend_open] + rust_replacement + backend[rust_end - backend_open:]
                else:
                    rust_replacement = rust_block[:1] + '\n            enabled: false,' + rust_block[1:]
                    backend_replacement = backend[:rust_open - backend_open] + rust_replacement + backend[rust_end - backend_open:]
            replacement_block = block[:backend_open] + backend_replacement + block[backend_end:]
        source = source[:start] + replacement_block + source[end:]
        path.write_text(source, encoding="utf-8")
        changed += 1
        print(f"Disabled only the Rust backend of {module_name} at {rel}:{line_no}; cpp/NDK backends retained.", flush=True)
    elif module_type == "aidl_interface" and (
        all(re.search(r"-java(?:-shallow|-constants)?$", x) for x in owners)
        or (rel, line_no) in dependent_backend_candidates
    ):
        # Generated Java variants normally match the AIDL interface name.
        # Imported-backend diagnostics instead name the consuming interface,
        # which may use a distinct *_interface module name. Trust the exact
        # diagnostic path/line in that case.
        expected = re.escape(module_name) + r"(?:-V[0-9]+)?-java(?:-shallow|-constants)?"
        if (rel, line_no) not in dependent_backend_candidates and not all(re.fullmatch(expected, x) for x in owners):
            raise SystemExit(f"AIDL Java owner does not match {module_name}: {sorted(owners)}")
        # Some pinned AIDL interfaces omit the java backend entirely. Soong
        # still exposes its default Java variant, so explicitly add a disabled
        # Java backend without touching cpp/ndk. If a backend exists, update
        # only its java sub-block; an already-disabled backend is a no-op.
        backend_match = re.search(r'\bbackend\s*:\s*\{', block)
        if not backend_match:
            close = block.rfind("}")
            if close < 0:
                raise SystemExit(f"Cannot locate end of AIDL interface {module_name}")
            replacement_block = (
                block[:close]
                + '    backend: {\n        java: { enabled: false, },\n    },\n'
                + block[close:]
            )
        else:
            backend_open = backend_match.end() - 1
            backend_end = matching_brace(block, backend_open)
            backend = block[backend_open:backend_end]
            java_match = re.search(r'\bjava\s*:\s*\{', backend)
            if not java_match:
                backend_replacement = backend[:1] + '\n        java: { enabled: false, },' + backend[1:]
            else:
                java_open = backend_open + java_match.end() - 1
                java_end = matching_brace(block, java_open)
                java_block = block[java_open:java_end]
                enabled_match = re.search(r'\benabled\s*:\s*(true|false)\b', java_block)
                if enabled_match and enabled_match.group(1) == "false":
                    backend_replacement = backend
                elif enabled_match:
                    java_replacement = java_block[:enabled_match.start(1)] + "false" + java_block[enabled_match.end(1):]
                    backend_replacement = backend[:java_open - backend_open] + java_replacement + backend[java_end - backend_open:]
                else:
                    java_replacement = java_block[:1] + '\n            enabled: false,' + java_block[1:]
                    backend_replacement = backend[:java_open - backend_open] + java_replacement + backend[java_end - backend_open:]
            replacement_block = block[:backend_open] + backend_replacement + block[backend_end:]
        source = source[:start] + replacement_block + source[end:]
        path.write_text(source, encoding="utf-8")
        changed += 1
        print(f"Disabled only the Java backend of {module_name} at {rel}:{line_no}; native/NDK backends retained.", flush=True)
    elif normalized_rel == "system/unwinding/libbacktrace/Android.bp" and module_name == "libbacktrace":
        # This module has an Android implementation and a separate Linux host
        # implementation. The missing libunwindstack reference is inside the
        # host-only target.linux block; keep the Android library intact.
        target_match = re.search(r'\btarget\s*:\s*\{', block)
        if not target_match:
            raise SystemExit("Cannot locate target block in libbacktrace declaration")
        target_open = target_match.end() - 1
        target_end = matching_brace(block, target_open)
        target_block = block[target_open:target_end]
        linux_match = re.search(r'\blinux\s*:\s*\{', target_block)
        if not linux_match:
            raise SystemExit("Cannot locate Linux host variant in libbacktrace declaration")
        linux_open = target_open + linux_match.end() - 1
        linux_end = matching_brace(block, linux_open)
        linux_block = block[linux_open:linux_end]
        enabled_match = re.search(r'\benabled\s*:\s*(true|false)\b', linux_block)
        if enabled_match and enabled_match.group(1) == "false":
            raise SystemExit("libbacktrace Linux host variant is already disabled but Soong still reports it")
        if enabled_match:
            linux_replacement = (
                linux_block[:enabled_match.start(1)] + "false"
                + linux_block[enabled_match.end(1):]
            )
        else:
            linux_replacement = linux_block[:1] + "\n                enabled: false," + linux_block[1:]
        replacement_block = (
            block[:linux_open] + linux_replacement + block[linux_end:]
        )
        source = source[:start] + replacement_block + source[end:]
        path.write_text(source, encoding="utf-8")
        changed += 1
        print(
            f"Disabled only libbacktrace's Linux host variant at {rel}:{line_no}; Android variant retained.",
            flush=True,
        )
    else:
        if module_type == "aidl_interface":
            raise SystemExit(f"Refusing to remove complete AIDL interface {module_name}; only Java backend pruning is allowed.")
        explicit_module = (
            (normalized_rel, module_name) in explicit_non_target
            or any(explicit_owner_aliases.get((normalized_rel, owner)) == module_name for owner in owners)
            or normalized_rel.startswith("frameworks/native/opengl/tests/")
            or normalized_rel.startswith("packages/modules/StatsD/tests/")
            or any(normalized_rel == path and module_name == prefix
                   and all(owner.startswith(prefix) for owner in owners)
                   for path, prefix in explicit_owner_prefixes)
            or (normalized_rel == "external/protobuf/Android.bp"
                and module_name == "libcore_private"
                and all(x.startswith("libcore_private.") for x in owners))
            # The Soong diagnostic names the public alias, while block_at()
            # resolves the underlying sysprop_library declaration name.
            or (normalized_rel == "system/core/init/sysprop/Android.bp"
                and module_name == "com.android.sysprop.init")
        )
        explicit_statsd_sdk = (
            normalized_rel == "packages/modules/StatsD/framework/Android.bp"
            and module_name == "framework-statsd"
            and all(x.startswith("framework-statsd.") for x in owners)
        )
        if not (all(x.endswith(".docs") for x in owners)
                or all(x.endswith("Overlay") for x in owners)
                or all(re.search(r"(^|[._-])tests?([._-]|[0-9]|$)", x.lower()) or x.lower().endswith("test") for x in owners)
                or explicit_module or explicit_statsd_sdk):
            raise SystemExit(f"Refusing whole-module removal for non-test declaration {module_name}.")
        tail = end
        while tail < len(source) and source[tail] in " \t":
            tail += 1
        if tail < len(source) and source[tail] == "\n":
            tail += 1
        path.write_text(source[:start] + source[tail:], encoding="utf-8")
        changed += 1
        print(f"Removed unrelated {module_type} {module_name} at {rel}:{line_no}.", flush=True)

print(f"Changed {changed} unrelated declaration(s); retrying Soong graph.", flush=True)
PY
    prune_rc=$?
    set -e
    if [[ "$prune_rc" != 0 ]]; then
      echo "Soong graph failed and the remaining diagnostics are not safe to prune automatically." >&2
      exit "$graph_rc"
    fi
  done
  if [[ "$graph_ok" != 1 ]]; then
    echo "Strict Soong validation did not complete after $fallback_passes fallback passes." >&2
    exit 1
  fi
)
echo "== Soong graph preflight completed; report saved =="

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
Curated Android.bp overlay report: soong-overlays-applied.txt
Curated Android.bp overlay checksums: soong-overlays.sha256
No NFC HAL, system image, vendor image, kernel, recovery, or ROM target was built.
EOF

echo "Build complete: $ARTIFACT_DIR"
