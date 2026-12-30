# Curated Soong Android.bp overlays and graph pruning

## Pre-sync-independent overlays

After Repo sync and before Soong starts, `apply-soong-overlays.py`:

1. Checks each synced upstream file against its recorded Git blob SHA-1.
2. Replaces it with the matching curated copy under `files/`.
3. Fails closed if the source file is missing or differs from the reviewed upstream blob.
4. Is idempotent: a file already equal to the curated copy is accepted.

The overlay copies preserve all upstream declarations except the exact modules listed in `manifest.json`. The native ICU4C build descriptions are untouched; in particular, the real `libicuuc` and `libicui18n` providers remain available.

The pinned manifest fetches `packages/modules/StatsD` from the AOSP remote at `refs/tags/android-12.1.0_r22`, not from the LineageOS fork. Its exact unrelated module declarations are therefore removed in-place rather than replaced with files from a different fork.

## One-pass dependency-closure pruning

Before strict Soong validation, `build-libnfc-nci-minimal.sh` asks the pinned Android 12L Soong to emit its JSON module graph:

```sh
SOONG_DUMP_JSON_MODULE_GRAPH=out/nfc-module-graph.json \
ALLOW_MISSING_DEPENDENCIES=true m json-module-graph
```

Missing dependencies are tolerated only during this graph-discovery pass; no stub modules are generated and the strict build runs with the variable unset.

`prune-soong-to-target.py` then:

1. Starts from the actual `libnfc-nci` module.
2. Walks every transitive dependency edge in the Soong graph, including variant dependencies.
3. Reads Soong's own `out/.module_paths/Android.bp.list` inventory.
4. Removes named module declarations outside the reachable set across all synced `Android.bp` files in one pass.
5. Preserves Soong module-type definitions, package/license metadata, and unnamed top-level constructs.
6. Writes a complete `soong-target-prune-report.txt` audit.

This is module-level pruning, not file-level deletion: if an `Android.bp` contains both required native libraries and unrelated Java/tests/tools, only unreachable declarations are removed. If the root module is absent, the graph format is unknown, or an Android.bp file cannot be parsed, the pruner fails closed.

The existing diagnostic classifier remains a safety net for issues not represented as normal graph edges. It is limited to five fallback passes by default rather than the previous 100-pass loop. The real build and both pristine/patched library builds run with missing dependencies disallowed.

## Provenance

Each full-file overlay entry records its upstream project, ref, and exact source-file blob SHA. If an upstream Android.bp changes, the overlay applier stops rather than silently applying a stale replacement. StatsD removals are module-name scoped because that project is pinned to an AOSP tag.
