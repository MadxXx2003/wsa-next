# Android 12L Native NFC + HAL Integration

Status: Stage 0 baseline audit in progress.

## Objective

Build and deploy a matched Android 12L ARM64 pair:

- WSA-Next HIDL 1.2 NFC HAL (the existing PN532-backed virtual NFCC implementation).
- A WSA-Next-patched Android 12L `libnfc-nci` / NFA implementation.

The initial scope intentionally retains Android's Java `NfcService`, NFC JNI interface, framework APIs, kernel, and unrelated vendor services. Those layers are audited for compatibility, but are not replaced unless evidence demonstrates that a change is necessary.

The HAL and NFA must share a documented NCI behavior contract. The HAL remains an NFCC/controller implementation; NFA remains the DH/host state machine. Neither side may fabricate physical target data or claim unsupported RF capabilities.

## Repository baseline

Audited branch: `pn532-aosp12-completion`.

Current HAL build:

- `android/nfc-hal/PcscNfc.cpp` and `service.cpp` are compiled into `android.hardware.nfc@1.2-service.pcsc`.
- Target: Android 12L / API 32, ARM64.
- Build uses Android NDK 27.3.13750724, Android 12.1.0_r1 VNDK v31, and separately pinned frozen HIDL 1.2 generated headers/libraries from VNDK v30 snapshots.
- The existing GitHub Actions Android job builds the HAL module, packages the vendor installer and policy-only Magisk module, and publishes artifacts.
- Existing workflow does **not** build `system/nfc`, `libnfc-nci`, NFA, NFC JNI, or the Android framework.
- `android/nfc-hal/Android.bp` describes the HAL binary only. There is no native NFC library source/build integration in this repository yet.
- Existing protocol tests are portable Windows/MSVC tests. They validate protocol helpers but do not currently prove integration with AOSP NFA state transitions.

Relevant existing files:

- `android/tools/build-nfc-hal.sh`
- `.github/workflows/nfc-pcsc-adb.yml`
- `android/nfc-hal/Android.bp`
- `android/nfc-hal/PcscNfc.cpp`
- `android/nfc-hal/Nci.h`
- `scripts/package-vendor-installer.sh`
- `scripts/package-magisk-module.sh`
- `magisk/INSTALL-NOTES.md`

## Initial AOSP source finding

The AOSP Android 12 `system/nfc/src/Android.bp` on the `android12-dev` branch builds `libnfc-nci` from the NFA, NCI, adaptation, GKI, LLCP, NDEF and tag sources, and links the NFC HIDL 1.0, 1.1 and 1.2 interfaces.

The Android 12 NFA discovery state machine has a noteworthy direct-activation special case in `nfa_dm_disc_sm_w4_all_discoveries()`: its comment describes unsolicited `RF_INTF_ACTIVATED_NTF` handling as being only for ISO15693. In that state, the code calls `nfa_dm_disc_notify_activation()`; if no matching discovery registration is found, it deactivates to IDLE. This is a concrete compatibility point to investigate for our single NFC-A ISO-DEP auto-activation path.

This source observation is not yet proof that it is the cause of the tablet's observed behavior. We must pin the exact `system/nfc` revision used by the installed ROM and trace the actual NFA state and event sequence before changing the state machine.

Initial references:

- https://android.googlesource.com/platform/system/nfc/+/refs/heads/android12-dev/src/Android.bp
- https://android.googlesource.com/platform/system/nfc/+/44eaad0fbf7112afdd8297760d8f80483ff889af/src/nfa/dm/nfa_dm_discover.cc

## Device baseline required

Before selecting the exact AOSP manifest/revision or replacing a native library, record from the target tablet:

- ROM name/build fingerprint and Android release/API level.
- Build ID, security patch level, product/device/codename.
- ABI and linker namespace context.
- Actual NFC HAL instance and service implementation.
- Actual `libnfc-nci.so` path, ELF build ID, package/partition owner and hash.
- NFC JNI/framework package versions.
- NFC configuration file locations and effective contents (redact secrets if any).
- Vendor VINTF declarations and NFC init service declaration.
- SELinux domain and relevant AVC denials.

Do not assume that the tablet runs a particular LineageOS release or that its source matches the generic AOSP `android12-dev` branch.

## Integration constraints

1. Preserve the Android 12 HIDL 1.2 ABI and callback semantics.
2. Build the native library against the exact platform/vendor baseline, not merely against a newer NDK sysroot.
3. Keep the framework/JNI boundary unchanged initially.
4. Audit `NfcService`, JNI, init, VINTF, SELinux, NFC config, vendor libraries and linker namespaces for assumptions that affect the replacement.
5. Do not install a native library built against a different Android platform revision without checking its dependencies and ABI.
6. Ship an NFC-only package with pre-install backups, hashes, build metadata and a tested rollback path.
7. Keep physical NFC data truthful: no fabricated UID, ATQA, SAK, ATS, ATR or activation parameters.

## Device baseline findings (SM-T585, 2026-12-29)

The user supplied the following read-only device evidence:

- Product: Samsung SM-T585 / `gtaxllte`, `gtaxlltexx`, ARM64.
- Framework package: `com.android.nfc`, versionName `12`, versionCode `32`, minSdk/targetSdk `32`, installed at `/system/app/NfcNci/NfcNci.apk`.
- Native library: `/system/lib64/libnfc-nci.so`, 946,528 bytes, SHA-256 `6035ecaa5af0f123f4dfdcbfdd78d241e75c711c721e76fa80b7157d92a72e6a`. The binary has been pulled by the user; ELF build ID, SONAME, NEEDED entries and undefined symbols remain to be inspected from the uploaded copy.
- Runtime HAL: `android.hardware.nfc@1.2-service.pcsc`, process PID 2621, SELinux domain `u:r:hal_nfc_default:s0`. Framework process `com.android.nfc` is PID 3932 in the captured process list.
- HIDL manager lists NFC `INfc/default` at 1.0, 1.1 and 1.2, all served by PID 2621.
- Vendor init service: `/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc`, user/group `system`, interface `android.hardware.nfc@1.2::INfc default`.
- VINTF manifest declares HIDL NFC 1.2, instance `default`.
- User confirmed NFC was switched OFF in the notification shade when `init.svc.nfc-pcsc` reported `stopping`. The process still existed (PID 2621) and HIDL remained registered. Treat this as the user-requested NFC-off lifecycle, not evidence of a HAL crash.
- Build-property inconsistency remains unresolved: `ro.build.version.release=12`, SDK 32 and build ID `SQ3A.220705.004`, but both system and vendor fingerprints identify `google/ryu/dragon:8.1.0/OPM1.171019.016/4503492`; `ro.treble.enabled=false` and `ro.vndk.version` is empty. These properties do not establish the true platform source revision.
- The captured logcat filter contains no NFC HAL fatal signal, linker failure, or NFC-specific SELinux denial. The listed AVCs concern unrelated app/zygote/GMS access.

## Stage 4 implementation started: activation-failure recovery

Confirmed source defect in `PcscNfc::PollLoop()`:

- Single-target discovery claimed `mTargetAnnounced` before attempting NFCC-side activation.
- If target selection or activation-notification construction failed, the HAL emitted `CORE_GENERIC_ERROR_NTF` but retained the announcement guard.
- The polling predicate requires `!mTargetAnnounced`, so the same session could become permanently unable to inventory another target.

Implemented on this branch:

1. Added `ResetAnnouncementAfterActivationFailure(std::atomic_bool&)` to portable `android/nfc-hal/Nci.h`. It atomically releases the single-target announcement gate and reports whether it actually transitioned.
2. On failed activation, `PollLoop()` now clears the stale advertised-target cache, releases the guard using that shared helper, emits the existing NCI generic activation-failure notification, and schedules a one-second retry cooldown. This permits fresh physical inventory while preventing a rapid notification/log storm for a persistently failing target.
3. Added `ActivationFailureReopensDiscoveryGate()` to `tests/nfc/ProtocolTests.cpp`, covering the true-to-false transition and idempotent repeated release.
4. Added `pn532-android12l-native-stack` to the existing NFC workflow's push branches so this branch runs the portable protocol tests and ARM64 HAL build.

This is a narrowly scoped recovery fix. It does not alter the successful one-target auto-activation packet, invent target metadata, change NFA behavior, or force the NFC service to remain active while Android NFC is disabled.

Validation status: source changes are committed; CI execution and hardware regression are pending. The portable test currently proves the atomic announcement-gate transition; integrated PollLoop/bridge fault-injection coverage is still required.

## Planned stages

- [ ] Stage 0: identify the installed tablet ROM/native NFC baseline and pin matching source revisions.
- [ ] Stage 1: import/pin Android 12L `system/nfc` source and produce a reproducible unmodified native-library build.
- [ ] Stage 2: trace NFA discovery/activation/deactivation state transitions and prove the direct-activation compatibility gap or rule it out.
- [ ] Stage 3: implement the smallest standards-consistent NFA change for the HAL contract.
- [ ] Stage 4: align HAL capability reporting, NCI command handling, event sequencing and error recovery (failed single-target activation guard recovery implemented; validation pending).
- [ ] Stage 5: add integrated NFA/HAL state-machine regression tests.
- [ ] Stage 6: build the matched ARM64 HAL and native library in one pinned environment.
- [ ] Stage 7: package an NFC-only install/rollback artifact.
- [ ] Stage 8: validate on the physical SM-T585 with discovery, activation, APDU exchange, sleep/reselection, deactivation and recovery.

## Acceptance criteria

The project is not considered complete merely because the two binaries compile. Completion requires:

- Matching source/platform revision and recorded dependency/build metadata.
- NCI conformance tests for discovery mapping, discovery notifications, selection, activation, errors, data credits and deactivation.
- State-machine tests for one-target automatic activation, multi-target host selection, failed activation recovery, sleep/reselection and target disappearance.
- Real PN532-backed card discovery and activation on the SM-T585.
- Successful real APDU exchange and repeatable deactivation/re-discovery.
- Verified rollback to the previous HAL/native NFC installation.
