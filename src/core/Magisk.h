// WSA-Next © 2026 Marek Wesołowski - wesmar
// Magisk mode: root for Android apps through the official Magisk (su for the apps granted in the
// Magisk app's Superuser tab, Zygisk, modules such as LSPosed) next to "0" confirmed with Windows
// Hello. Magisk 31 asks nothing when an app runs su: root is granted per app ahead of time.
//
// WSA-Next does not ship Magisk. It downloads the newest release of topjohnwu/Magisk from GitHub
// (Magisk-v*.apk), checks it against the SHA-256 GitHub lists for that file, and keeps it in
// %ProgramFiles%\WSA-Next\Magisk, where only administrators write: the elevated background host
// hands exactly that APK to Android (biometrics/ElevationBridge), where it runs as root before
// zygote (android/device/wsa/wsa_x86_64/magisk). The host checks the file's SHA-256 again every
// time, so nothing else can slip in.
#pragma once
#include "support/Common.h"
#include <cstdint>
#include <filesystem>
#include <optional>
#include <stop_token>
#include <string>

namespace WN::Core::Magisk {

struct Release {
    std::wstring version;  // "v31.1"
    std::wstring url;      // of Magisk-v31.1.apk
    std::uint64_t size = 0;
    std::wstring sha256;   // lower-case hex, as GitHub lists it
};

// The newest release on GitHub (api.github.com/repos/topjohnwu/Magisk/releases/latest). When the
// API refuses (it answers anonymous requests 60 times an hour per address, then HTTP 403; #80) or
// cannot be reached: the APK already kept here, else the release this WSA-Next knows, with its
// SHA-256 built in.
Result<Release> Latest(std::stop_token stop);

// Downloads and checks it, then keeps it as the APK Magisk mode uses.
Result<> Download(const Release& release, const ProgressFn& progress, const LogFn& log, std::stop_token stop);

struct Stored {
    std::filesystem::path apk;
    std::wstring version, sha256;
};
// The APK kept for Magisk mode, if its file still has the SHA-256 recorded with it.
std::optional<Stored> Verified();
// The folder (%ProgramFiles%\WSA-Next\Magisk); removed with WSA-Next.
std::filesystem::path Folder();

}  // namespace WN::Core::Magisk
