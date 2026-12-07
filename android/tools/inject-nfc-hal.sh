#!/usr/bin/env bash
# WSA-Next © 2026 Marek Wesołowski
# Inject the standalone NFC HAL into an existing Android 15 system_ext VHDX.
# This avoids rebuilding AOSP: only the small system_ext image is edited.
#
# Usage: inject-nfc-hal.sh <system_ext.vhdx> <android.hardware.nfc-service.wsa> <output.vhdx> [--reinject]
set -euo pipefail

INPUT=${1:?system_ext.vhdx input is required}
BINARY=${2:?built NFC HAL binary is required}
OUTPUT=${3:?output VHDX is required}
REINJECT_MODE=${4:---no-reinject}
case "$REINJECT_MODE" in
    --reinject|--no-reinject) ;;
    *) echo "Fourth argument must be --reinject or --no-reinject." >&2; exit 2 ;;
esac
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SOURCE_NFC_DIR="$ROOT/android/device/wsa/wsa_x86_64/nfc"
ARTIFACT_DIR=$(dirname "$BINARY")
SIDECAR_NAMES=(
    android.hardware.nfc-service.wsa.rc
    android.hardware.nfc-service.wsa.xml
    android.hardware.nfc.xml
)
if [[ -f "$ARTIFACT_DIR/${SIDECAR_NAMES[0]}" &&
      -f "$ARTIFACT_DIR/${SIDECAR_NAMES[1]}" &&
      -f "$ARTIFACT_DIR/${SIDECAR_NAMES[2]}" ]]; then
    NFC_DIR="$ARTIFACT_DIR"
else
    NFC_DIR="$SOURCE_NFC_DIR"
fi

[[ -f $INPUT ]] || { echo "Missing system_ext image: $INPUT" >&2; exit 2; }
[[ -f $BINARY ]] || { echo "Missing NFC HAL binary: $BINARY" >&2; exit 2; }
for sidecar in "${SIDECAR_NAMES[@]}"; do
    [[ -f "$NFC_DIR/$sidecar" ]] || {
        echo "Missing NFC injection sidecar: $sidecar" >&2
        echo "Expected it beside the HAL binary ($ARTIFACT_DIR) or in $SOURCE_NFC_DIR." >&2
        exit 2
    }
done
for tool in qemu-img debugfs e2fsck dumpe2fs resize2fs python3; do
    command -v "$tool" >/dev/null || { echo "$tool is required." >&2; exit 2; }
done

WORK=$(mktemp -d)
trap 'rm -rf "$WORK"' EXIT
RAW="$WORK/system_ext.raw"
LABEL="$WORK/selinux-label"
FILE_CONTEXTS="$WORK/system_ext_file_contexts"
POLICY="$WORK/system_ext_sepolicy.cil"

log() { printf '[nfc-image] %s\n' "$*" >&2; }
dump_file() {
    local image_path=$1 output=$2
    if debugfs -R "stat $image_path" "$RAW" 2>/dev/null | grep -q '^Inode:'; then
        debugfs -R "dump $image_path $output" "$RAW" >/dev/null 2>&1
    else
        : > "$output"
    fi
}
replace_file() {
    local source=$1 image_path=$2 mode=$3 label_source=$4
    local label_file="$WORK/label.bin"
    local image_parent image_name
    image_parent=${image_path%/*}
    image_name=${image_path##*/}
    debugfs -R "ea_get -f $label_file $label_source security.selinux" "$RAW" >/dev/null 2>&1
    [[ -s $label_file ]] || { echo "Could not preserve SELinux label from $label_source." >&2; exit 1; }
    debugfs -w -R "rm $image_path" "$RAW" >/dev/null 2>&1 || true

    # Write from inside the target directory. This avoids debugfs 1.44.1
    # storing an absolute slash-containing destination as a literal name
    # in the root directory.
    debugfs -w -R "cd $image_parent" "$RAW" >/dev/null 2>&1
    debugfs -w -R "write $source $image_name" "$RAW" >/dev/null

    debugfs -w -f - "$RAW" >/dev/null 2>&1 <<EOF
sif $image_path mode 0100$mode
sif $image_path uid 0
sif $image_path gid 0
ea_set -f $label_file $image_path security.selinux
EOF
    rm -f "$label_file"
}

log "Converting system_ext VHDX to a writable ext4 image"
qemu-img convert -q -f vhdx -O raw "$INPUT" "$RAW"

# AOSP Mainline images inherit BOARD_EXT4_SHARE_DUP_BLOCKS=true. Their ext4 shared_blocks
# feature is read-only: debugfs must not replace file contents until all shared blocks have
# been unshared. Grow the filesystem temporarily so e2fsck has room to copy shared blocks.
read -r ORIGINAL_BLOCKS BLOCK_SIZE < <(
    dumpe2fs -h "$RAW" 2>/dev/null | awk -F: '
        /^Block count:/ { gsub(/[[:space:]]/, "", $2); blocks = $2 }
        /^Block size:/  { gsub(/[[:space:]]/, "", $2); block_size = $2 }
        END {
            if (blocks ~ /^[0-9]+$/ && block_size ~ /^[0-9]+$/)
                print blocks, block_size
        }'
)
[[ -n ${ORIGINAL_BLOCKS:-} && -n ${BLOCK_SIZE:-} ]] || {
    echo "Could not read the ext4 block count and block size from system_ext." >&2
    exit 1
}
FEATURES=$(dumpe2fs -h "$RAW" 2>/dev/null | sed -n 's/^Filesystem features:[[:space:]]*//p')

# Detect an earlier NFC injection before touching any files. A stock Android NFC
# permission XML is not considered an injection marker; the service, init/VINTF
# declarations, executable file-context rule, and SELinux domain memberships are.
PRE_CONTEXTS="$WORK/pre_system_ext_file_contexts"
PRE_POLICY="$WORK/pre_system_ext_sepolicy.cil"
dump_file /etc/selinux/system_ext_file_contexts "$PRE_CONTEXTS"
dump_file /etc/selinux/system_ext_sepolicy.cil "$PRE_POLICY"

INJECTION_MARKERS=0
for image_path in \
    /bin/hw/android.hardware.nfc-service.wsa \
    /etc/init/android.hardware.nfc-service.wsa.rc \
    /etc/vintf/manifest/android.hardware.nfc-service.wsa.xml; do
    if debugfs -R "stat $image_path" "$RAW" 2>/dev/null | grep -q '^Inode:'; then
        ((INJECTION_MARKERS += 1))
    fi
done

if grep -Fq '/system_ext/bin/hw/android\.hardware\.nfc-service\.wsa' "$PRE_CONTEXTS"; then
    ((INJECTION_MARKERS += 1))
fi

if python3 - "$PRE_POLICY" <<'PY'
import pathlib
import re
import sys

text = pathlib.Path(sys.argv[1]).read_text(encoding="utf-8")
domain = "hal_bluetooth_wsa"
for attribute in ("halserverdomain", "hal_nfc", "hal_nfc_server"):
    pattern = re.compile(r"\(typeattributeset\s+" + attribute + r"\s+\(([^()]*)\)\)")
    match = pattern.search(text)
    if not match or domain not in match.group(1).split():
        raise SystemExit(1)
PY
then
    ((INJECTION_MARKERS += 1))
fi

if (( INJECTION_MARKERS > 0 )); then
    if [[ "$REINJECT_MODE" != "--reinject" ]]; then
        echo "An existing or partial NFC injection was detected ($INJECTION_MARKERS/5 markers)." >&2
        echo "Refusing an accidental second pass. Re-run the PowerShell wrapper with -Reinject to refresh it." >&2
        exit 3
    fi
    if (( INJECTION_MARKERS == 5 )); then
        log "Detected a complete prior NFC injection; -Reinject confirmed, refreshing files without duplicating policy/context entries"
    else
        log "Detected a partial prior NFC injection ($INJECTION_MARKERS/5 markers); -Reinject confirmed, attempting to complete/refresh it"
    fi
else
    if [[ "$REINJECT_MODE" == "--reinject" ]]; then
        log "-Reinject was specified, but no prior NFC injection markers were found; proceeding with a first injection"
    else
        log "No prior NFC injection detected; proceeding with first injection"
    fi
fi

UNSHARED=0
if grep -qw shared_blocks <<< "$FEATURES"; then
    log "Detected ext4 shared_blocks; expanding and unsharing before any file replacement"
    truncate -s +256M "$RAW"
    resize2fs "$RAW" > "$WORK/resize-expand.log" 2>&1 || {
        cat "$WORK/resize-expand.log" >&2
        exit 1
    }
    if e2fsck -fy -E unshare_blocks "$RAW" > "$WORK/unshare.log" 2>&1; then
        :
    else
        status=$?
        if (( status > 1 )); then
            cat "$WORK/unshare.log" >&2
            exit "$status"
        fi
    fi
    FEATURES=$(dumpe2fs -h "$RAW" 2>/dev/null | sed -n 's/^Filesystem features:[[:space:]]*//p')
    if grep -qw shared_blocks <<< "$FEATURES"; then
        echo "e2fsck did not remove the ext4 shared_blocks feature; refusing to modify the image." >&2
        cat "$WORK/unshare.log" >&2
        exit 1
    fi
    UNSHARED=1
    log "All ext4 shared blocks are unshared"
fi

# Install the service, init definition, VINTF declaration and Android's NFC feature declaration.
replace_file "$BINARY" /bin/hw/android.hardware.nfc-service.wsa 755 /bin/hw/android.hardware.bluetooth-service.wsa
replace_file "$NFC_DIR/android.hardware.nfc-service.wsa.rc" /etc/init/android.hardware.nfc-service.wsa.rc 644 /etc/init/android.hardware.bluetooth-service.wsa.rc
replace_file "$NFC_DIR/android.hardware.nfc-service.wsa.xml" /etc/vintf/manifest/android.hardware.nfc-service.wsa.xml 644 /etc/vintf/manifest/android.hardware.bluetooth-service.wsa.xml
replace_file "$NFC_DIR/android.hardware.nfc.xml" /etc/permissions/android.hardware.nfc.xml 644 /etc/permissions/android.hardware.fingerprint.xml

# Extend the runtime file-context database. replace_file preserves each file's SELinux xattr;
# the executable reuses hal_bluetooth_wsa_exec, whose domain already has AF_VSOCK listen/accept.
dump_file /etc/selinux/system_ext_file_contexts "$FILE_CONTEXTS"
if ! grep -Fq '/system_ext/bin/hw/android\.hardware\.nfc-service\.wsa' "$FILE_CONTEXTS"; then
    printf '%s\n' '/system_ext/bin/hw/android\.hardware\.nfc-service\.wsa    u:object_r:hal_bluetooth_wsa_exec:s0' >> "$FILE_CONTEXTS"
fi
replace_file "$FILE_CONTEXTS" /etc/selinux/system_ext_file_contexts 644 /etc/selinux/system_ext_file_contexts

# Fail closed if the executable's SELinux domain-transition mapping is missing.
grep -Fq '/system_ext/bin/hw/android\.hardware\.nfc-service\.wsa    u:object_r:hal_bluetooth_wsa_exec:s0' "$FILE_CONTEXTS" || {
    echo "NFC HAL executable file-context mapping is missing." >&2
    exit 1
}

# Android 15 plat_service_contexts already labels android.hardware.nfc.INfc/default
# as hal_nfc_service. Do not duplicate that platform-owned service mapping in system_ext.
#
# Reuse the platform's existing hal_nfc and hal_nfc_server attributes instead of rebuilding the
# Android SELinux policy from source. init notices the changed CIL hash and compiles the policy
# fragments on boot. These are the CIL equivalents of:
#   hal_server_domain(hal_bluetooth_wsa, hal_nfc)
dump_file /etc/selinux/system_ext_sepolicy.cil "$POLICY"
python3 - "$POLICY" <<'PY'
import pathlib
import re
import sys

path = pathlib.Path(sys.argv[1])
text = path.read_text(encoding="utf-8")
domain = "hal_bluetooth_wsa"
for attribute in ("halserverdomain", "hal_nfc", "hal_nfc_server"):
    pattern = re.compile(r"\(typeattributeset\s+" + attribute + r"\s+\(([^()]*)\)\)")
    match = pattern.search(text)
    if match:
        members = match.group(1).split()
        if domain not in members:
            members.append(domain)
            text = text[:match.start(1)] + " ".join(members) + text[match.end(1):]
    else:
        text += f"\n(typeattributeset {attribute} ({domain}))\n"
# Verify every membership required by hal_server_domain(domain, hal_nfc).
for attribute in ("halserverdomain", "hal_nfc", "hal_nfc_server"):
    pattern = re.compile(r"\(typeattributeset\s+" + attribute + r"\s+\(([^()]*)\)\)")
    match = pattern.search(text)
    if not match or domain not in match.group(1).split():
        raise SystemExit(f"Failed to add {domain} to SELinux attribute {attribute}")
path.write_text(text, encoding="utf-8")
PY
replace_file "$POLICY" /etc/selinux/system_ext_sepolicy.cil 644 /etc/selinux/system_ext_sepolicy.cil

log "Checking the modified ext4 filesystem"
if ! e2fsck -fn "$RAW" > "$WORK/e2fsck.log" 2>&1; then
    cat "$WORK/e2fsck.log" >&2
    exit 1
fi

if [[ $UNSHARED == 1 ]]; then
    # Return close to the original image size, but retain enough room for the now-unshared
    # filesystem and the files added above. resize2fs -P is an estimate, so keep an extra 4 MiB.
    MIN_BLOCKS=$(resize2fs -P "$RAW" 2>&1 |
        awk -F: '/Estimated minimum size of the filesystem:/ {
            gsub(/[[:space:]]/, "", $2); print $2
        }')
    [[ $MIN_BLOCKS =~ ^[0-9]+$ ]] || {
        echo "Could not estimate the minimum ext4 size after unsharing." >&2
        exit 1
    }
    TARGET_BLOCKS=$((ORIGINAL_BLOCKS + 512))
    MIN_WITH_MARGIN=$((MIN_BLOCKS + 1024))
    (( TARGET_BLOCKS < MIN_WITH_MARGIN )) && TARGET_BLOCKS=$MIN_WITH_MARGIN
    log "Shrinking the unshared ext4 filesystem to $TARGET_BLOCKS blocks"
    resize2fs "$RAW" "$TARGET_BLOCKS" > "$WORK/resize-shrink.log" 2>&1 || {
        cat "$WORK/resize-shrink.log" >&2
        exit 1
    }
    truncate -s $((TARGET_BLOCKS * BLOCK_SIZE)) "$RAW"
    if ! e2fsck -fn "$RAW" > "$WORK/e2fsck-final.log" 2>&1; then
        cat "$WORK/e2fsck-final.log" >&2
        exit 1
    fi
fi

mkdir -p "$(dirname "$OUTPUT")"
log "Writing dynamic VHDX: $OUTPUT"
qemu-img convert -q -f raw -O vhdx -o subformat=dynamic "$RAW" "$OUTPUT"
log "NFC HAL injected; no AOSP build was performed"
