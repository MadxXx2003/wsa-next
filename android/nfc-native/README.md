# Patched Android 12L native NFC stack

Target ROM baseline (read from the actual SM-T585):

- Device: Samsung SM-T585, `gtaxllte`, ARM64.
- ROM display ID: `lineage_gtaxllte-userdebug 12 SQ3A.220705.004 eng.k9100i.20230824.100816 test-keys`.
- Build incremental: `eng.k9100i.20230824.100816`.
- Build date: Unix `1692868032` = 2023-08-24.
- API: 32 / Android 12.
- Installed native library: `/system/lib64/libnfc-nci.so`, 946,528 bytes.
- Installed SHA-256: `6035ecaa5af0f123f4dfdcbfdd78d241e75c711c721e76fa80b7157d92a72e6a`.
- Installed ELF Build ID: `9a910899f886da995aab211bafaa19b1`.
- SONAME: `libnfc-nci.so`; ELF64 AArch64; Android API note 32.

## Upstream source baseline

The ROM's device manifest is based on LineageOS 19.1. The supplied LineageOS platform manifest snapshot is commit `2edb0c1023cd6bd69ea13c4887c91d91a314c684`. The XDA-linked device manifest repository is:

- https://github.com/SeifHossam17/gtaxl-manifests/tree/lineage-19.1
- Its README initializes `LineageOS/android` at `lineage-19.1` and uses the gtaxl local manifest.
- The local manifest replaces selected framework/BPF/netd/device/vendor/kernel projects, but does not replace `system/nfc`. Therefore the NFC source candidate is `LineageOS/android_system_nfc`, branch `lineage-19.1`.

The manifest branch is not a historical immutable ROM build manifest. The device's exact repo manifest and project SHAs from 2023-08-24 have not been recovered. Do not describe the branch tip as the exact source used by the installed ZIP until it is matched.

## Native library build and linking

The installed ELF's direct DT_NEEDED set is:

```
libcutils.so
liblog.so
libhardware.so
libz.so
libchrome.so
libbase.so
libstatslog.so
libhidlbase.so
libutils.so
android.hardware.nfc@1.0.so
android.hardware.nfc@1.1.so
android.hardware.nfc@1.2.so
libc++.so
libc.so
libm.so
libdl.so
```

The native NFC source is pinned to `LineageOS/android_system_nfc` commit `4514f6081f3a7ffabfacd83c0330ddbc774a77d5`, the latest `lineage-19.1` commit returned at or before the installed ROM timestamp. The following content blob IDs identify files at that commit (blob IDs are not repository commit IDs):\n\n- `system/nfc/src/Android.bp`: `f691c4a29c6f6db5ce635162a3bd4c860e3fe1f2`.\n- `system/nfc/src/nfa/dm/nfa_dm_discover.cc`: `09254343f6b089ea4b22159a6728071ed08ef738`.\n- `system/nfc/utils/Android.bp`: `d8a5e9d1faed193b86c8c6d7603d7a565b615274`.\n- LineageOS manifest `default.xml` on `lineage-19.1`: `9478a8f3ed44caa4dd3ea6a6a0df82c2520301c8`.\n- gtaxl local `roomservice.xml`: `21e6aada80e701385713b8f47e0557db66f43197`.\n\nThe LineageOS 19.1 `src/Android.bp` for `libnfc-nci` declares the platform dependencies, the three NFC HIDL interfaces, and static `libnfcutils`. It compiles NFA, NCI, adaptation, GKI, LLCP, NDEF and tag sources. The `utils/Android.bp` defines `libnfcutils` from `utils/config.cc` and `utils/ringbuffer.cc`, and that static library itself links `libbase`. The manifest includes the required platform projects such as `build/make`, `build/soong`, `build/blueprint`, `bionic`, `external/libchrome`, `hardware/interfaces`, `system/core`, `system/libbase`, `system/libhidl` and `system/nfc`.

We must not link the native library using the current HAL-only NDK/VNDK script. That script deliberately builds a standalone HIDL service and is not a valid platform build environment for `libnfc-nci`. The NFA library must be built with the matching Android/LineageOS Soong graph so generated stats, HIDL headers, libc++, Bionic, libchrome, libbase, libhardware, libutils, libhidlbase and NFC utility sources agree. The dependencies are obtained/built from the source tree; do not download arbitrary runtime .so files from the tablet and use them as link inputs.

A full ROM image is not needed as an output. However, Soong needs a coherent platform source checkout and dependency graph. A small NDK-only compilation is not sufficient. A standard GitHub-hosted runner may also lack the disk space and memory for a complete LineageOS source sync/build; first build strategy should use a persistent/self-hosted runner or a deliberately minimized source graph, not pretend the existing runner can build the whole platform.

## Initial NFA compatibility patch

`patches/0001-accept-select-for-already-active-single-target.patch` adds a narrowly scoped idempotent-selection path:

- If NFA is already in `NFA_DM_RFST_POLL_ACTIVE`, it compares the requested discovery ID, protocol and RF interface with the currently activated target recorded by `nfa_dm_disc_notify_activation()`.
- An exact match is reported as `NFA_SELECT_RESULT_EVT / NFA_STATUS_OK` without sending a second `RF_DISCOVER_SELECT` command to an already-active NFCC.
- A mismatch or any other state retains the existing failure behavior.

Why this is the first candidate: the custom HAL performs single-target auto-activation, while Android's framework can issue its selection request asynchronously. If the activation notification reaches NFA first, NFA transitions to POLL_ACTIVE and the later selection request currently falls through to the "wrong state" failure. This patch makes only that already-satisfied operation idempotent.

This is a candidate compatibility patch, not yet validated against the target binary/source revision. Before treating it as final, apply it to the exact source checkout, compile, and add an NFA state-machine regression test for:
1. DISCOVER_NTF -> matching ACTIVATED_NTF -> matching late SELECT (success, no second select command).
2. Same sequence with mismatched discovery ID/protocol/interface (failure).
3. Normal DISCOVER_NTF -> SELECT -> SELECT_RSP -> ACTIVATED_NTF (unchanged).
4. Activation failure/deactivation/re-discovery (no stale active-selection acceptance).

## Next build stages

1. Recover the exact LineageOS repo manifest / project SHAs used by the 2023-08-24 ROM if possible; otherwise pin a clearly labelled closest source baseline.
2. Build unmodified `libnfc-nci.so` with Soong and compare ELF Build ID, exported/undefined symbols, DT_NEEDED, CFI and sanitizer flags against the device library.
3. Apply the NFA patch and add state-machine tests.
4. Build the patched native library and custom HIDL 1.2 HAL from one compatible source/toolchain graph.
5. Compare the output ABI against the device binary and existing JNI/framework expectations.
6. Package only after a tested backup/rollback route exists. Never overwrite the live system library as an initial test.



## Native build implementation

The first complete Soong build path is now implemented:

- `android/tools/build-nfc-native.sh` pins `system/nfc` to commit `4514f6081f3a7ffabfacd83c0330ddbc774a77d5`, builds the pristine `libnfc-nci`, applies the reviewed patch set, then builds the patched library.
- It records the resolved `repo manifest -r`, source SHA, patch checksums, binary SHA-256, ELF headers, dynamic dependencies, notes and dynamic symbol tables.
- `android/nfc-native/BUILD.md` documents provisioning and running the full LineageOS source tree.
- `.github/workflows/nfc-native-build.yml` provides a manual workflow for a persistent self-hosted Linux x86-64 runner labelled `android-source-builder`. It deliberately does not try to sync/build the complete Android platform on a standard hosted runner.

The NFC source SHA is pinned to the latest `lineage-19.1` commit at or before the ROM timestamp. It is a timestamp-derived candidate, not proof of the exact commit used by the original ROM build. The full Soong build has not yet been executed: it requires the complete platform checkout and the labelled self-hosted runner. Do not describe the native library as built until that workflow produces both binaries and ELF reports.

The NFA patch-application CI gate is green: workflow run `52453440822` completed successfully for the corrected patch.
