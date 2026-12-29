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
- Native library: `/system/lib64/libnfc-nci.so`, 946,528 bytes, SHA-256 `6035ecaa5af0f123f4dfdcbfdd78d241e75c711c721e76fa80b7157d92a72e6a`. ELF inspection of the uploaded copy: ELF64 AArch64 ET_DYN; SONAME `libnfc-nci.so`; Android API note 32; Build ID `9a910899f886da995aab211bafaa19b1`; 1,244 dynamic symbols (1,071 defined / 172 undefined); CFI instrumentation present.
- Runtime HAL: `android.hardware.nfc@1.2-service.pcsc`, process PID 2621, SELinux domain `u:r:hal_nfc_default:s0`. Framework process `com.android.nfc` is PID 3932 in the captured process list.
- HIDL manager lists NFC `INfc/default` at 1.0, 1.1 and 1.2, all served by PID 2621.
- Vendor init service: `/vendor/bin/hw/android.hardware.nfc@1.2-service.pcsc`, user/group `system`, interface `android.hardware.nfc@1.2::INfc default`.
- VINTF manifest declares HIDL NFC 1.2, instance `default`.
- User confirmed NFC was switched OFF in the notification shade when `init.svc.nfc-pcsc` reported `stopping`. The process still existed (PID 2621) and HIDL remained registered. Treat this as the user-requested NFC-off lifecycle, not evidence of a HAL crash.
- ROM identity is now established from the device's build properties: `lineage_gtaxllte-userdebug 12 SQ3A.220705.004 eng.k9100i.20230824.100816 test-keys`; `ro.build.date.utc=1692868032` (2023-08-24), incremental `eng.k9100i.20230824.100816`, SDK 32. The Google Android 8.1 system/vendor fingerprint values are inherited or overridden metadata and must not be treated as the running OS identity. The actual running ROM is the custom LineageOS 19.1-based gtaxllte build.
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


## Corrected ROM identity and native source target (2026-12-29)

The user confirmed the ROM is the unofficial LineageOS 19.1 build published for the gtaxl family by the XDA developer. Device properties now identify the installed build precisely:

```
ro.build.date.utc=1692868032
ro.build.version.incremental=eng.k9100i.20230824.100816
ro.build.display.id=lineage_gtaxllte-userdebug 12 SQ3A.220705.004 eng.k9100i.20230824.100816 test-keys
```

The build timestamp corresponds to 2023-08-24. This is the ROM build date, not proof of the exact source commit SHAs used by its build machine.

The developer's published manifest is `SeifHossam17/gtaxl-manifests`, branch `lineage-19.1`. Its README initializes `LineageOS/android` on `lineage-19.1`; the local `roomservice.xml` overrides selected framework, BPF, netd, device, vendor, kernel and Samsung BSP repositories. It does not override `system/nfc`. Thus the native NFC source candidate is `LineageOS/android_system_nfc`, branch `lineage-19.1`. The exact historical manifest/project SHAs for the 2023-08-24 ROM are still unavailable, so this branch is a source candidate rather than a proven byte-for-byte source match.

The LineageOS 19.1 `src/Android.bp` defines `libnfc-nci` with shared dependencies `libcutils`, `liblog`, `libdl`, `libhardware`, `libz`, `libchrome`, `libbase`, `libstatslog`, `libhidlbase`, `libutils`, and NFC HIDL 1.0/1.1/1.2; it statically links `libnfcutils`. The source list includes NFA, NCI, adaptation, GKI, LLCP, NDEF and tag implementations. This agrees with the installed ELF's direct dependency set, except that the ELF's DT_NEEDED list also includes the standard C/C++ runtime and math libraries.

Do not use the existing NDK-only HAL build script to build `libnfc-nci`. It is a separate executable HAL build and does not supply the complete Soong dependency graph or matching generated platform headers. The native library must be built in a coherent LineageOS/Android 12L platform tree. We need source dependencies and generated link targets, not a collection of arbitrary prebuilt tablet .so files.

## Initial native NFA compatibility patch (candidate; validation pending)

Added `android/nfc-native/patches/0001-accept-select-for-already-active-single-target.patch`.

The patch adds a strict idempotent path to `nfa_dm_rf_discover_select()`: when NFA is already in `NFA_DM_RFST_POLL_ACTIVE`, it compares the requested RF discovery ID, protocol and RF interface against the active target fields populated by `nfa_dm_disc_notify_activation()`. An exact match reports `NFA_SELECT_RESULT_EVT` with `NFA_STATUS_OK` without sending another `RF_DISCOVER_SELECT`. Mismatches and all other states retain the original failure behavior.

Rationale: the PN532 HAL's single-target auto-activation can complete before the framework's asynchronous selection request reaches NFA. The activation notification moves NFA to POLL_ACTIVE; the late matching selection currently fails the existing W4_HOST_SELECT-only guard. The exact-match path treats that request as already satisfied. It does not synthesize target metadata or bypass the activation notification.

Added `android/nfc-native/check-patches.sh` and a CI job that clones LineageOS `system/nfc` branch `lineage-19.1` and checks patch applicability. This is source-application validation only; it does not compile `libnfc-nci` or prove the runtime sequence. The first attempt to run a local clone in this environment failed because outbound DNS/network access is unavailable. The CI result must be checked before considering patch application verified.

Required regression cases before accepting the patch:
1. Discover notification, matching auto-activation notification, then late matching selection: success, no second select command.
2. Same sequence with a mismatched discovery ID, protocol or interface: failure.
3. Normal host selection followed by selection response and activation: unchanged.
4. Failed activation/deactivation/re-discovery: no stale active-target match.
5. Real PN532 APDU exchange, deactivation, and rediscovery on the SM-T585.

The patch is an initial compatibility candidate. Do not call the native stack complete or flash the library until these tests and the matched-source build pass.


## CI patch-application failure and correction (2026-12-29)

Workflow run `52453097539` (`NFC PC/SC ADB bridge`) was inspected at job/step level. The `nfa-patch-compat` job failed specifically at `Validate WSA-Next NFA patches apply cleanly`, with:

```
error: patch failed: src/nfa/dm/nfa_dm_discover.cc:2719
error: src/nfa/dm/nfa_dm_discover.cc: patch does not apply
```

This was a patch packaging/context failure, not a compiler failure. In the same workflow run, the Android ARM64 HAL build and Windows host protocol tests/build completed successfully; other independent jobs were still running when inspected.

Replaced the original patch with a minimal-context unified diff in commit `0c8de2f15f49e398c9ed35e83e2fb4d700d2dadf`. The new hunk includes exact surrounding source lines and changes only the W4_HOST_SELECT/late-active-selection branch. A local `git apply --check` against a fixture reproducing the exact upstream source context passed. This verifies patch syntax/context shape, but it is not yet a rerun against a fresh full upstream clone in GitHub Actions. Do not mark the CI job green until that exact check passes.

Next verification: rerun the workflow against the new branch head, then add state-machine regression tests and compile the native library. The compatibility patch remains a candidate until runtime ordering and active-target fields are verified by tests.


## Source-pin correction (2026-12-29)

The supplied LineageOS manifest repository URL resolves to commit `2edb0c1023cd6bd69ea13c4887c91d91a314c684` (2023-08-08). Its `default.xml` maps `system/nfc` to `LineageOS/android_system_nfc` on `lineage-19.1`; it does not contain the NFC source itself.

The installed ROM build cutoff is `2023-08-24T09:07:12Z`. Querying the NFC project's `lineage-19.1` history at that cutoff returns `4514f6081f3a7ffabfacd83c0330ddbc774a77d5` (committer date 2023-07-07 19:03:33 UTC). The current branch tip is a 2026 commit and must not be used as the 2023 baseline. The pinned commit contains the three `activated_*` fields referenced by the current late-select patch, and the target function has the expected pre-patch control flow.

The native build script now requires the supplied manifest checkout SHA and checks out the explicit NFC SHA. This still does **not** lock every LineageOS dependency project to its 2023 revision: the manifest contains moving branch references. Each run records `repo manifest -r`; a fully historical build still requires recovery/pinning of all dependency project SHAs.
