#!/usr/bin/env python3
"""Prune every Soong module outside the transitive dependency closure of a target."""
from __future__ import annotations

import argparse
import json
import pathlib
import re
import os
import tempfile


KEEP_TYPES = {
    "package", "license", "soong_config_module_type",
    "soong_config_module_type_import", "soong_config_string_variable",
    "soong_config_bool_variable", "soong_config_value_variable",
}


def fail(message: str) -> None:
    raise SystemExit("ERROR: " + message)


def load_graph(path: pathlib.Path) -> list[dict]:
    try:
        data = json.loads(path.read_text(encoding="utf-8"))
    except Exception as exc:
        fail(f"cannot read Soong module graph {path}: {exc}")
    if isinstance(data, list):
        modules = data
    elif isinstance(data, dict):
        modules = next((data[k] for k in ("Modules", "modules", "ModuleGraph", "module_graph")
                        if isinstance(data.get(k), list)), None)
        if modules is None:
            fail("unrecognized Soong graph JSON shape")
    else:
        fail("unrecognized Soong graph JSON root")
    valid = [m for m in modules if isinstance(m, dict) and isinstance(m.get("Name"), str)]
    if not valid:
        fail("Soong module graph contains no named modules")
    return valid


def variation_key(value):
    # Soong's JSON graph records the exact selected target variation on each
    # dependency edge in Deps[].Variations. DependencyVariations describes
    # the variation requested before mutators and is NOT the target node key.
    if value is None:
        return ()
    if not isinstance(value, dict):
        fail(f"invalid Soong variation map: {value!r}")
    return tuple(sorted(value.items()))


def dependency_closure(modules: list[dict], root: str) -> tuple[set[str], dict[str, list[str]]]:
    by_name: dict[str, list[int]] = {}
    by_variant: dict[tuple[str, tuple], int] = {}
    for index, module in enumerate(modules):
        name = module["Name"]
        by_name.setdefault(name, []).append(index)
        key = (name, variation_key(module.get("Variations")))
        if key in by_variant:
            fail(f"duplicate Soong graph node for {key!r}; refusing ambiguous traversal")
        by_variant[key] = index
    if root not in by_name:
        similar = sorted(n for n in by_name if root.lower() in n.lower() or n.lower() in root.lower())
        fail(f"target module {root!r} absent from graph; similar names: {similar[:20]}")

    roots = by_name[root]
    # The selected product's root is normally one shared/device variant. If
    # several root variants are exported, start from all of them; dependency
    # edges remain variant-exact from this point onward.
    queue = [(i, [root]) for i in roots]
    visited: set[int] = set()
    paths: dict[str, list[str]] = {}
    while queue:
        index, path = queue.pop()
        if index in visited:
            continue
        visited.add(index)
        module = modules[index]
        paths.setdefault(module["Name"], path)
        deps = module.get("Deps", [])
        if not isinstance(deps, list):
            fail(f"invalid Deps field in module {module.get('Name')}")
        for dep in deps:
            if not isinstance(dep, dict) or not isinstance(dep.get("Name"), str):
                fail(f"unrecognized Soong dependency entry in {module.get('Name')}: {dep!r}")
            target_key = (dep["Name"], variation_key(dep.get("Variations")))
            target_index = by_variant.get(target_key)
            if target_index is None:
                fail(
                    f"graph edge has no exact target node: {module['Name']} "
                    f"-> {dep['Name']} variations={dep.get('Variations')!r}"
                )
            queue.append((target_index, path + [dep["Name"]]))

    reachable = {modules[i]["Name"] for i in visited}
    return reachable, paths


def matching_brace(source: str, opening: int) -> int:
    depth, state, i = 0, "code", opening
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
    raise ValueError("unbalanced Android.bp braces")


def top_level_blocks(source: str):
    lines = source.splitlines(keepends=True)
    offsets, pos = [], 0
    for line in lines:
        offsets.append(pos)
        pos += len(line)
    header_re = re.compile(r"^([A-Za-z0-9_]+)\s*\{\s*(?://.*)?$")
    name_re = re.compile(r'^(?: {2,4}|\t)name\s*:\s*"([^"]+)"\s*,?\s*(?://.*)?$')
    for line_no, raw in enumerate(lines):
        header = header_re.fullmatch(raw.rstrip("\r\n"))
        if not header:
            continue
        start = offsets[line_no]
        opening = start + raw.index("{")
        end = matching_brace(source, opening)
        module_name = None
        for item in source[start:end].splitlines()[1:]:
            match = name_re.fullmatch(item.rstrip("\r\n"))
            if match:
                module_name = match.group(1)
                break
        yield start, end, header.group(1), module_name


def atomic_write(path: pathlib.Path, content: str) -> None:
    mode = path.stat().st_mode
    fd, tmp = tempfile.mkstemp(prefix=".nfc-soong-prune.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as stream:
            stream.write(content)
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--top", required=True, type=pathlib.Path)
    parser.add_argument("--graph", required=True, type=pathlib.Path)
    parser.add_argument("--target", default="libnfc-nci")
    parser.add_argument("--report", required=True, type=pathlib.Path)
    args = parser.parse_args()
    top = args.top.resolve()
    if not (top / "build/envsetup.sh").is_file():
        fail(f"not an Android source tree: {top}")
    modules = load_graph(args.graph.resolve())
    reachable, dependency_paths = dependency_closure(modules, args.target)

    inventory = top / "out/.module_paths/Android.bp.list"
    if not inventory.is_file():
        fail(f"Soong Android.bp inventory missing: {inventory}")
    paths = []
    for raw in inventory.read_text(encoding="utf-8", errors="replace").splitlines():
        if not raw.strip():
            continue
        candidate = pathlib.Path(raw.strip())
        if not candidate.is_absolute():
            candidate = top / candidate
        candidate = candidate.resolve()
        if top not in candidate.parents or candidate.name != "Android.bp":
            fail(f"unsafe Android.bp inventory entry: {raw}")
        if candidate.is_file():
            paths.append(candidate)
    if not paths:
        fail("Soong Android.bp inventory is empty")

    removed, changed_files, retained = 0, 0, 0
    by_type: dict[str, int] = {}
    report = [
        f"target={args.target}", f"graph_variants={len(modules)}",
        f"reachable_module_names={len(reachable)}", f"android_bp_files={len(set(paths))}",
    ]
    # Emit representative dependency paths for the ICU modules implicated by
    # previous strict-Soong failures. These prove whether each declaration is
    # truly required by this target's selected variant graph.
    for name in ("icu4j", "icu4j-icutzdata-jarjar", "currysrc", "libicuuc", "libicui18n"):
        if name in dependency_paths:
            report.append(f"reachable_path {name}=" + " -> ".join(dependency_paths[name]))
        else:
            report.append(f"not_reachable {name}")

    declaration_names = set()
    for path in sorted(set(paths)):
        source = path.read_text(encoding="utf-8")
        blocks = list(top_level_blocks(source))
        removals = []
        for start, end, module_type, module_name in blocks:
            if module_name is None or module_type in KEEP_TYPES:
                continue
            declaration_names.add(module_name)
            if module_name in reachable:
                retained += 1
            else:
                removals.append((start, end, module_type, module_name))
        if not removals:
            continue
        for start, end, module_type, module_name in reversed(removals):
            source = source[:start] + source[end:]
            removed += 1
            by_type[module_type] = by_type.get(module_type, 0) + 1
        atomic_write(path, source)
        changed_files += 1
        for _, _, module_type, module_name in removals:
            report.append(f"removed {path.relative_to(top)} type={module_type} name={module_name}")

    # Native ICU4C is retained only when the target graph actually depends on
    # it; ICU4J/currysrc must never be kept merely because another host variant
    # of a shared module name points at them.
    report.extend([
        f"removed_modules={removed}", f"removed_files={changed_files}",
        f"retained_named_declarations={retained}",
        "removed_by_type=" + json.dumps(by_type, sort_keys=True),
    ])
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text("\n".join(report) + "\n", encoding="utf-8")
    print("\n".join(report[-5:]), flush=True)
    print(f"Pruned {removed} out-of-closure declarations across {changed_files} Android.bp files.", flush=True)


if __name__ == "__main__":
    main()
)
    for line_no, raw in enumerate(lines):
        header = header_re.fullmatch(raw.rstrip("\r\n"))
        if not header:
            continue
        start = offsets[line_no]
        opening = start + raw.index("{")
        end = matching_brace(source, opening)
        module_name = None
        for item in source[start:end].splitlines()[1:]:
            match = name_re.fullmatch(item.rstrip("\r\n"))
            if match:
                module_name = match.group(1)
                break
        yield start, end, header.group(1), module_name


def atomic_write(path: pathlib.Path, content: str) -> None:
    mode = path.stat().st_mode
    fd, tmp = tempfile.mkstemp(prefix=".nfc-soong-prune.", dir=str(path.parent))
    try:
        with os.fdopen(fd, "w", encoding="utf-8", newline="") as stream:
            stream.write(content)
        os.chmod(tmp, mode)
        os.replace(tmp, path)
    finally:
        if os.path.exists(tmp):
            os.unlink(tmp)


def main() -> None:
    parser = argparse.ArgumentParser()
    parser.add_argument("--top", required=True, type=pathlib.Path)
    parser.add_argument("--graph", required=True, type=pathlib.Path)
    parser.add_argument("--target", default="libnfc-nci")
    parser.add_argument("--report", required=True, type=pathlib.Path)
    args = parser.parse_args()
    top = args.top.resolve()
    if not (top / "build/envsetup.sh").is_file():
        fail(f"not an Android source tree: {top}")
    modules = load_graph(args.graph.resolve())
    reachable = dependency_closure(modules, args.target)

    inventory = top / "out/.module_paths/Android.bp.list"
    if not inventory.is_file():
        fail(f"Soong Android.bp inventory missing: {inventory}")
    paths = []
    for raw in inventory.read_text(encoding="utf-8", errors="replace").splitlines():
        if not raw.strip():
            continue
        candidate = pathlib.Path(raw.strip())
        if not candidate.is_absolute():
            candidate = top / candidate
        candidate = candidate.resolve()
        if top not in candidate.parents or candidate.name != "Android.bp":
            fail(f"unsafe Android.bp inventory entry: {raw}")
        if candidate.is_file():
            paths.append(candidate)
    if not paths:
        fail("Soong Android.bp inventory is empty")

    removed, changed_files, retained = 0, 0, 0
    by_type: dict[str, int] = {}
    report = [
        f"target={args.target}", f"graph_variants={len(modules)}",
        f"reachable_module_names={len(reachable)}", f"android_bp_files={len(set(paths))}",
    ]
    for path in sorted(set(paths)):
        source = path.read_text(encoding="utf-8")
        blocks = list(top_level_blocks(source))
        removals = []
        for start, end, module_type, module_name in blocks:
            if module_name is None or module_type in KEEP_TYPES:
                continue
            if module_name in reachable:
                retained += 1
            else:
                removals.append((start, end, module_type, module_name))
        if not removals:
            continue
        for start, end, module_type, module_name in reversed(removals):
            source = source[:start] + source[end:]
            removed += 1
            by_type[module_type] = by_type.get(module_type, 0) + 1
        atomic_write(path, source)
        changed_files += 1
        for _, _, module_type, module_name in removals:
            report.append(f"removed {path.relative_to(top)} type={module_type} name={module_name}")

    report.extend([
        f"removed_modules={removed}", f"removed_files={changed_files}",
        f"retained_named_declarations={retained}",
        "removed_by_type=" + json.dumps(by_type, sort_keys=True),
    ])
    args.report.parent.mkdir(parents=True, exist_ok=True)
    args.report.write_text("\n".join(report) + "\n", encoding="utf-8")
    print("\n".join(report[-5:]), flush=True)
    print(f"Pruned {removed} out-of-closure declarations across {changed_files} Android.bp files.", flush=True)


if __name__ == "__main__":
    main()
