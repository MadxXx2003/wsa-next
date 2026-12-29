# Building the Android 12L native NFC library

This build is deliberately separate from `build-nfc-hal.sh`. The latter is an NDK-based build for the standalone HIDL service and is not a valid toolchain for AOSP's `libnfc-nci`.

## Source baseline

- ROM family: unofficial LineageOS 19.1 for Samsung gtaxllte / SM-T585.
- Native NFC project: `LineageOS/android_system_nfc`.
- Installed ROM build timestamp: `1692868032` = `2023-08-24T09:07:12Z`.
- NFC source branch: `lineage-19.1`.
- LineageOS manifest repository commit: `2edb0c1023cd6bd69ea13c4887c91d91a314c684`.
- NFC source revision: `4514f6081f3a7ffabfacd83c0330ddbc774a77d5` (committer date 2023-07-07 19:03:33 UTC), the latest `lineage-19.1` NFC commit returned at or before the ROM build timestamp.
- Both revisions are checked by the build script and written to the build artifacts.
- Build module: Soong `libnfc-nci`.
- Initial target: `aosp_arm64-userdebug`.
- This corrects the earlier later-commit pin: the native NFC project is now selected at the installed ROM's actual build timestamp. The platform dependency projects still need to be synced from a matching historical manifest and pinned to their own latest commits at or before this timestamp before the result can be called a fully reproducible historical ROM source build. The script records the resolved platform manifest so this limitation is visible rather than silently claiming all projects are date-pinned.

The pinned NFC commit includes upstream safety fixes and is the source against which the current compatibility patch was checked. Platform dependencies are supplied by the complete LineageOS 19.1 source checkout. The build script records `repo manifest -r` so every resolved project SHA used for a build is preserved with its outputs.

## Provision the platform source tree

Use a Linux x86-64 build host with the Android/LineageOS build prerequisites, repo tool, Git, Python, Java, a supported Clang toolchain supplied by the source tree, and substantial free disk/RAM. A persistent host is recommended; a normal GitHub-hosted runner is not a suitable place to sync and build the full Android platform graph.

From the build host:

```bash
mkdir -p ~/android/lineage-19.1
cd ~/android/lineage-19.1
repo init -u https://github.com/LineageOS/android.git -b 2edb0c1023cd6bd69ea13c4887c91d91a314c684
repo sync -c -j4
```

This is a large source sync. Do not use a shallow/NDK-only source tree: Soong must resolve the NFC library's complete platform dependency graph, including Bionic, libc++, libchrome, libbase, libhardware, libutils, libhidlbase, generated stats and NFC HIDL 1.0/1.1/1.2.

The manifest repository itself is pinned to the supplied 2023 commit, and `system/nfc` is pinned to the 2023 cutoff commit above. The manifest's project entries still refer to moving LineageOS branches for many projects; therefore this is a controlled NFC source baseline, not yet a byte-for-byte reconstruction of every platform dependency used by the ROM. The build script records `repo manifest -r` so the actual dependency SHAs used by each run remain auditable. Do not describe the result as an exact full-ROM source reproduction until every dependency project is pinned.

## Build the native library and custom HAL together

Clone this repository on the same Linux build host, then set `ANDROID_BUILD_TOP` to the platform tree:

```bash
export ANDROID_BUILD_TOP="$HOME/android/lineage-19.1"
bash android/tools/build-nfc-native.sh
```

The script:

1. Checks the platform tree and required tools.
2. Fetches `origin/lineage-19.1` in `system/nfc` and selects its latest reachable commit at or before `2023-08-24T09:07:12Z`. It refuses to overwrite local changes.
3. Captures the resolved platform repo manifest and patch hashes.
4. Builds the unmodified `libnfc-nci` with Soong.
5. Applies all reviewed patches using `check-patches.sh`.
6. Builds the patched `libnfc-nci` with Soong.
7. Saves each library, SHA-256, ELF header, dynamic dependency list, build notes and dynamic symbol table.

Outputs are written to `out/nfc-native/` in this repository. The output set contains `libnfc-nci-pristine.so`, `libnfc-nci-patched.so`, and pristine/patched `android.hardware.nfc@1.2-service.pcsc` binaries with matching ELF reports. This builds the modules; it does not create a flashable ROM/ZIP or modify the device.

The first run requires a clean `system/nfc` git checkout. The script intentionally stops rather than discarding unrelated local changes. The script applies patches only for the patched build and automatically restores the original clean NFC checkout on exit. It refuses to start if the checkout already has local changes.

## What the build does not claim

A successful Soong build proves that the native module compiles and links against the selected platform graph. It does not by itself prove that the pristine output is byte-identical to the tablet's installed library, that the runtime linker namespace is compatible, or that the NFA behavior is correct on the PN532. The original device ELF is recorded separately in the project; compare its ELF class, machine, SONAME, DT_NEEDED and exported/undefined symbol sets against the pristine output before considering deployment.

The current NFA compatibility patch is narrow: it accepts a late SELECT only when the NFCC is already in POLL_ACTIVE and the discovery ID, protocol and RF interface match the activated target. More patches must be based on state-machine traces and regression tests, not speculative changes.

## CI

`.github/workflows/nfc-native-build.yml` is a manually dispatched build workflow for a self-hosted Linux runner labelled `android-source-builder`. The runner must have the complete platform checkout available in its `ANDROID_BUILD_TOP` environment variable. The workflow is intentionally not assigned to a standard hosted runner, which cannot reliably provision the full Android source/build graph within ordinary runner disk and memory limits.
