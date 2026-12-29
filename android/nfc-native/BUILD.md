# Building the Android 12L native NFC library

This build is deliberately separate from `build-nfc-hal.sh`. The latter is an NDK-based build for the standalone HIDL service and is not a valid toolchain for AOSP's `libnfc-nci`.

## Source baseline

- ROM family: unofficial LineageOS 19.1 for Samsung gtaxllte / SM-T585.
- Native NFC project: `LineageOS/android_system_nfc`.
- NFC source commit pinned by the build script: `a5f4581c985d16d4467b51b06269001a3db4742b`.
- Build module: Soong `libnfc-nci`.
- Initial target: `aosp_arm64-userdebug`.
- The historical project SHAs from the tablet's 2023-08-24 ROM build have not been recovered. This is a pinned, later LineageOS 19.1 source baseline, not a claim of exact historical reproduction.

The pinned NFC commit includes upstream safety fixes and is the source against which the current compatibility patch was checked. Platform dependencies are supplied by the complete LineageOS 19.1 source checkout. The build script records `repo manifest -r` so every resolved project SHA used for a build is preserved with its outputs.

## Provision the platform source tree

Use a Linux x86-64 build host with the Android/LineageOS build prerequisites, repo tool, Git, Python, Java, a supported Clang toolchain supplied by the source tree, and substantial free disk/RAM. A persistent host is recommended; a normal GitHub-hosted runner is not a suitable place to sync and build the full Android platform graph.

From the build host:

```bash
mkdir -p ~/android/lineage-19.1
cd ~/android/lineage-19.1
repo init -u https://github.com/LineageOS/android.git -b lineage-19.1
repo sync -c -j4
```

This is a large source sync. Do not use a shallow/NDK-only source tree: Soong must resolve the NFC library's complete platform dependency graph, including Bionic, libc++, libchrome, libbase, libhardware, libutils, libhidlbase, generated stats and NFC HIDL 1.0/1.1/1.2.

The branch manifest is mutable. The build script writes a resolved `platform-manifest.xml` into the artifact directory; retain it with the binaries. For a repeat build, initialize/sync from that resolved manifest snapshot rather than silently accepting newer platform project revisions.

## Build pristine and patched libraries

Clone this repository on the same Linux build host, then set `ANDROID_BUILD_TOP` to the platform tree:

```bash
export ANDROID_BUILD_TOP="$HOME/android/lineage-19.1"
bash android/tools/build-nfc-native.sh
```

The script:

1. Checks the platform tree and required tools.
2. Checks out the pinned `system/nfc` commit.
3. Captures the resolved platform repo manifest and patch hashes.
4. Builds the unmodified `libnfc-nci` with Soong.
5. Applies all reviewed patches using `check-patches.sh`.
6. Builds the patched `libnfc-nci` with Soong.
7. Saves each library, SHA-256, ELF header, dynamic dependency list, build notes and dynamic symbol table.

Outputs are written to `out/nfc-native/` in this repository. No device is accessed or modified.

The first run requires a clean `system/nfc` git checkout. The script intentionally stops rather than discarding unrelated local changes. After the script applies patches, restore the NFC project to the pinned commit before starting a fresh build run.

## What the build does not claim

A successful Soong build proves that the native module compiles and links against the selected platform graph. It does not by itself prove that the pristine output is byte-identical to the tablet's installed library, that the runtime linker namespace is compatible, or that the NFA behavior is correct on the PN532. The original device ELF is recorded separately in the project; compare its ELF class, machine, SONAME, DT_NEEDED and exported/undefined symbol sets against the pristine output before considering deployment.

The current NFA compatibility patch is narrow: it accepts a late SELECT only when the NFCC is already in POLL_ACTIVE and the discovery ID, protocol and RF interface match the activated target. More patches must be based on state-machine traces and regression tests, not speculative changes.

## CI

`.github/workflows/nfc-native-build.yml` is a manually dispatched build workflow for a self-hosted Linux runner labelled `android-source-builder`. The runner must have the complete platform checkout available in its `ANDROID_BUILD_TOP` environment variable. The workflow is intentionally not assigned to a standard hosted runner, which cannot reliably provision the full Android source/build graph within ordinary runner disk and memory limits.
