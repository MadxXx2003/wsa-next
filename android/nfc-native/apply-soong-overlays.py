#!/usr/bin/env python3
"""Apply audited Android.bp overlays to a synced LineageOS 19.1 source tree."""
from __future__ import annotations

import hashlib
import json
import os
import pathlib
import stat
import sys
import tempfile


def git_blob_sha(data: bytes) -> str:
    header = b"blob " + str(len(data)).encode("ascii") + b"\0"
    return hashlib.sha1(header + data).hexdigest()


def fail(message: str) -> None:
    raise SystemExit("ERROR: " + message)


def main() -> None:
    if len(sys.argv) not in (2, 3):
        fail("usage: apply-soong-overlays.py ANDROID_TOP [REPORT_PATH]")
    top = pathlib.Path(sys.argv[1]).resolve()
    repo_root = pathlib.Path(__file__).resolve().parents[2]
    overlay_root = repo_root / "android/nfc-native/soong-overlays"
    manifest_path = overlay_root / "manifest.json"
    if not (top / "build/envsetup.sh").is_file():
        fail(f"not an Android source tree: {top}")
    manifest = json.loads(manifest_path.read_text(encoding="utf-8"))
    if manifest.get("schema_version") != 1:
        fail("unsupported overlay manifest schema")

    report = []
    for entry in manifest["entries"]:
        rel = pathlib.PurePosixPath(entry["path"])
        overlay_rel = pathlib.PurePosixPath(entry["overlay_path"])
        if (rel.is_absolute() or ".." in rel.parts
                or overlay_rel.is_absolute() or ".." in overlay_rel.parts):
            fail(f"unsafe manifest path: {rel} / {overlay_rel}")
        target = (top / pathlib.Path(*rel.parts)).resolve()
        overlay = (repo_root / pathlib.Path(*overlay_rel.parts)).resolve()
        if top not in target.parents or overlay_root not in overlay.parents:
            fail(f"path escapes expected root: {rel} / {overlay_rel}")
        if not target.is_file() or not overlay.is_file():
            fail(f"missing source or overlay file: {rel}")

        upstream = target.read_bytes()
        curated = overlay.read_bytes()
        upstream_sha = git_blob_sha(upstream)
        curated_sha = git_blob_sha(curated)
        expected = entry["source_blob_sha"]
        if upstream_sha == curated_sha:
            status = "already-applied"
        elif upstream_sha == expected:
            mode = stat.S_IMODE(target.stat().st_mode)
            fd, tmp_name = tempfile.mkstemp(
                prefix=".Android.bp.overlay.", dir=str(target.parent)
            )
            try:
                with os.fdopen(fd, "wb") as stream:
                    stream.write(curated)
                os.chmod(tmp_name, mode)
                os.replace(tmp_name, target)
            finally:
                if os.path.exists(tmp_name):
                    os.unlink(tmp_name)
            status = "replaced"
        else:
            fail(
                f"{rel} does not match expected upstream blob: "
                f"found {upstream_sha}, expected {expected} "
                f"(curated blob {curated_sha})"
            )

        line = (
            f"{status} {rel} upstream={expected} curated={curated_sha} "
            f"removed={len(entry.get('removed', []))}"
        )
        report.append(line)
        print(line, flush=True)

    # StatsD is an AOSP-remote project in the pinned manifest, not a LineageOS
    # project. Prune its exact module declarations in-place instead of copying
    # Android.bp files from a different fork/ref and risking unrelated drift.
    def matching_brace(source: str, opening: int) -> int:
        depth = 0
        state = "code"
        i = opening
        while i < len(source):
            ch = source[i]
            nxt = source[i + 1] if i + 1 < len(source) else ""
            if state == "string":
                if ch == "\\\\":
                    i += 2
                    continue
                if ch == '"':
                    state = "code"
            elif state == "line_comment":
                if ch == "\\n":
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
        raise ValueError("unbalanced Android.bp braces")

    for prune in manifest.get("post_sync_prunes", []):
        rel = pathlib.PurePosixPath(prune["path"])
        if rel.is_absolute() or ".." in rel.parts:
            fail(f"unsafe post-sync prune path: {rel}")
        target = (top / pathlib.Path(*rel.parts)).resolve()
        if top not in target.parents or not target.is_file():
            fail(f"missing or unsafe post-sync prune target: {rel}")
        source = target.read_text(encoding="utf-8")
        module_type = prune["module_type"]
        module_name = prune["module_name"]
        matches = []
        for header in __import__("re").finditer(
            r"(?m)^([A-Za-z0-9_]+)\\s*\\{\\s*$", source
        ):
            if header.group(1) != module_type:
                continue
            opening = source.index("{", header.start())
            end = matching_brace(source, opening)
            block = source[header.start():end]
            name_match = __import__("re").search(
                r'\\bname\\s*:\\s*"([^"]+)"', block
            )
            if name_match and name_match.group(1) == module_name:
                matches.append((header.start(), end))
        if len(matches) > 1:
            fail(f"ambiguous {module_type} {module_name} declarations in {rel}")
        if not matches:
            line = f"already-absent {rel} module={module_name}"
        else:
            start, end = matches[0]
            while end < len(source) and source[end] in " \\t":
                end += 1
            if end < len(source) and source[end] == "\\r":
                end += 1
            if end < len(source) and source[end] == "\\n":
                end += 1
            while end < len(source) and source[end] == "\\n":
                end += 1
            target.write_text(source[:start] + source[end:], encoding="utf-8")
            line = f"pruned {rel} module={module_name} source={prune['upstream_ref']}"
        report.append(line)
        print(line, flush=True)

    report_text = "\\n".join(report) + "\\n"
    if len(sys.argv) == 3:
        report_path = pathlib.Path(sys.argv[2]).resolve()
        report_path.parent.mkdir(parents=True, exist_ok=True)
        report_path.write_text(report_text, encoding="utf-8")
    print(f"Applied/verified {len(report)} curated Android.bp overlays.")


if __name__ == "__main__":
    main()
