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

# Generate Soong's global graph, then iteratively prune only unrelated
# Java/API-doc/test declarations that fail because this product intentionally
# does not generate the full Android platform Java SDK. Never synthesize fake
# SDK stubs, and never prune native NFC dependencies. Each candidate is taken
# from Soong's own diagnostic file/line and must have an unmistakably
# non-production name (generated -java variant, .docs, test, or resource overlay).
echo "== Soong graph preflight with narrow unrelated-module pruning =="
(
  cd "$ANDROID_TOP"
  set +u
  # shellcheck disable=SC1091
  source build/envsetup.sh
  lunch "$PRODUCT"
  set -o pipefail
  : > "$ARTIFACT_DIR/soong-graph-preflight.log"
  graph_ok=0
  for pass in $(seq 1 10); do
    pass_log="$ARTIFACT_DIR/soong-graph-preflight-pass-$pass.log"
    echo "== Soong graph pass $pass/10 =="
    set +e
    ALLOW_MISSING_DEPENDENCIES=true m -j"$JOBS" nothing 2>&1 | tee "$pass_log"
    graph_rc=${PIPESTATUS[0]}
    set -e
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
diagnostics = re.findall(
    r'^error: (.+?/Android\.bp):(\d+):\d+: "([^"]+)" depends on undefined module "([^"]+)"',
    log,
    re.M,
)
if not diagnostics:
    print("No safely classifiable undefined-module diagnostics; stopping without modifying source.")
    raise SystemExit(2)

def safe_to_prune(owner):
    low = owner.lower()
    return (
        owner.endswith("-java")
        or owner.endswith(".docs")
        or owner.endswith("Overlay")
        or re.search(r'(^|[._-])(test|tests)([._-]|$)', low) is not None
        or low.endswith("test")
    )

# Process bottom-up within each file so line numbers remain valid.
candidates = {}
unsafe = []
for rel, line, owner, missing in diagnostics:
    if not safe_to_prune(owner):
        unsafe.append((rel, line, owner, missing))
        continue
    candidates.setdefault((rel, int(line)), set()).add(owner)

if unsafe:
    print("Unclassified errors (not pruning these production/unknown modules):")
    for item in unsafe[:30]:
        print("  " + ":".join(map(str, item)))
if not candidates:
    print("No unrelated Java/docs/test/overlay module declarations can be safely pruned.")
    raise SystemExit(2)

removed = 0
for (rel, line_no), owners in sorted(candidates.items(), key=lambda x: (x[0][0], -x[0][1])):
    path = (top / rel).resolve()
    if top not in path.parents or not path.is_file():
        raise SystemExit(f"Refusing path outside source tree or missing file: {rel}")
    source = path.read_text(encoding="utf-8")
    lines = source.splitlines(keepends=True)
    if line_no < 1 or line_no > len(lines):
        raise SystemExit(f"Diagnostic line is outside {rel}: {line_no}")
    start = sum(len(x) for x in lines[:line_no-1])
    # Soong reports the declaration's opening line. Balance braces to remove
    # exactly that top-level module, preserving all neighboring declarations.
    opening = source.find("{", start)
    if opening < 0 or source[start:opening].strip() == "":
        raise SystemExit(f"Cannot locate module opening brace at {rel}:{line_no}")
    depth = 0
    end = None
    in_string = False
    escaped = False
    for pos in range(opening, len(source)):
        ch = source[pos]
        if in_string:
            if escaped:
                escaped = False
            elif ch == "\\\\":
                escaped = True
            elif ch == '"':
                in_string = False
            continue
        if ch == '"':
            in_string = True
        elif ch == "{":
            depth += 1
        elif ch == "}":
            depth -= 1
            if depth == 0:
                end = pos + 1
                break
    if end is None:
        raise SystemExit(f"Unbalanced module braces at {rel}:{line_no}")
    block = source[start:end]
    if not re.search(r'\bname\s*:', block):
        raise SystemExit(f"Refusing to remove block without a name property at {rel}:{line_no}")
    # Generated AIDL Java variants are reported at their aidl_interface
    # declaration. Removing that interface is acceptable only for the
    # explicitly non-NFC Java/test owners classified above.
    while end < len(source) and source[end] in " \\t":
        end += 1
    if end < len(source) and source[end] == "\\n":
        end += 1
    path.write_text(source[:start] + source[end:], encoding="utf-8")
    removed += 1
    print(f"Pruned unrelated module declaration at {rel}:{line_no} (Soong owner(s): {', '.join(sorted(owners))}).")

print(f"Pruned {removed} unrelated module declaration(s); retrying Soong graph.")
PY
    prune_rc=$?
    set -e
    if [[ "$prune_rc" != 0 ]]; then
      echo "Soong graph failed and the remaining diagnostics are not safe to prune automatically." >&2
      exit "$graph_rc"
    fi
  done
  if [[ "$graph_ok" != 1 ]]; then
    echo "Soong graph did not complete after 10 narrow pruning passes." >&2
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
No NFC HAL, system image, vendor image, kernel, recovery, or ROM target was built.
EOF

echo "Build complete: $ARTIFACT_DIR"
