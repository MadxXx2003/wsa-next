#!/usr/bin/env bash
# Validate/apply the WSA-Next NFA compatibility patches to a LineageOS system/nfc checkout.
set -euo pipefail

ROOT=$(cd "$(dirname "$0")/../.." && pwd)
SYSTEM_NFC_DIR=${1:?Usage: $0 /path/to/LineageOS/system/nfc}
PATCH_DIR="$ROOT/android/nfc-native/patches"

[[ -d "$SYSTEM_NFC_DIR/.git" ]] || {
  echo "Not a git checkout: $SYSTEM_NFC_DIR" >&2
  exit 2
}

for patch in "$PATCH_DIR"/*.patch; do
  [[ -f "$patch" ]] || continue
  echo "Checking $(basename "$patch")"
  git -C "$SYSTEM_NFC_DIR" apply --check "$patch"
done

if [[ "${2:-}" == "--apply" ]]; then
  for patch in "$PATCH_DIR"/*.patch; do
    [[ -f "$patch" ]] || continue
    git -C "$SYSTEM_NFC_DIR" apply "$patch"
  done
  echo "All NFA patches applied."
else
  echo "All NFA patches apply cleanly. Pass --apply to modify the checkout."
fi
