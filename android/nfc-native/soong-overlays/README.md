# Curated Soong Android.bp overlays

These are full-file replacements for selected Android.bp files from the LineageOS 19.1 projects used by the NFC-only build.

## Application

After Repo sync and before Soong starts, `apply-soong-overlays.py`:

1. Checks each synced upstream file against its recorded Git blob SHA-1.
2. Replaces it with the matching curated copy under `files/`.
3. Fails closed if the source file is missing or differs from the reviewed upstream blob.
4. Is idempotent: a file already equal to the curated copy is accepted.

The overlay copies preserve all upstream declarations except the exact modules listed in `manifest.json`. The native ICU4C build descriptions are untouched; in particular, the real `libicuuc` and `libicui18n` providers remain available to SQLite.

## Scope

The current overlays move the known post-sync edits out of the workflow and pre-prune unrelated ICU Java/API/test modules, StatsD test/service/APEX/SDK modules, SurfaceFlinger-only declarations, the lshal test, a Bionic loader test and host export, Lineage kernel-header generation, and unrelated VINTF declarations.

The Soong diagnostic pruner in `build-libnfc-nci-minimal.sh` is intentionally unchanged. It remains the fallback for unrelated declarations not covered here.

## Provenance

Each entry records the upstream project repository, `lineage-19.1` ref, and exact source-file blob SHA. If an upstream Android.bp changes, the applier stops rather than silently applying a stale replacement.
