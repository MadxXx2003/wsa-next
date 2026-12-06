// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "core/Magisk.h"
#include "core/Install.h"
#include "net/Downloader.h"
#include "support/Json.h"
#include "support/Text.h"
#include <algorithm>
#include <cwctype>
#include <fstream>
#include <sstream>

namespace WN::Core::Magisk {
namespace fs = std::filesystem;
namespace {

constexpr wchar_t kLatestRelease[] = L"https://api.github.com/repos/topjohnwu/Magisk/releases/latest";
constexpr wchar_t kApkName[] = L"Magisk.apk";
constexpr wchar_t kInfoName[] = L"Magisk.txt";  // "version sha256"

// The release WSA-Next was tested with, as GitHub lists it: for when the API refuses (#80).
constexpr wchar_t kKnownVersion[] = L"v31.1";
constexpr wchar_t kKnownUrl[] = L"https://github.com/topjohnwu/Magisk/releases/download/v31.1/Magisk-v31.1.apk";
constexpr std::uint64_t kKnownSize = 10679283;
constexpr wchar_t kKnownSha256[] = L"89cefac0a318afa39fb3880c45c87b036c05bc1ebf02a7a715b7f8d7c26ac6e7";

bool IsHex64(const std::wstring& s) {
    return s.size() == 64 && std::ranges::all_of(s, [](wchar_t c) { return std::iswxdigit(c) != 0; });
}

// "Magisk-v31.1.apk", not the debug build or anything else of the release.
bool IsReleaseApk(const std::wstring& name) {
    return name.starts_with(L"Magisk-v") && name.ends_with(L".apk") && name.find(L"debug") == std::wstring::npos;
}

}  // namespace

fs::path Folder() { return HostFolder() / L"Magisk"; }

Result<Release> Latest(std::stop_token stop) {
    auto body = Net::FetchText(kLatestRelease, 1u << 20, stop);
    if (!body) {
        if (stop.stop_requested()) return Fail(body.error());
        // Download keeps a stored APK with the same SHA-256 as it is.
        if (const auto stored = Verified()) {
            std::error_code ec;
            const std::uint64_t size = fs::file_size(stored->apk, ec);
            return Release{stored->version, kKnownUrl, ec ? 0 : size, stored->sha256};
        }
        return Release{kKnownVersion, kKnownUrl, kKnownSize, kKnownSha256};
    }
    auto json = Json::Parse(*body);
    if (!json || !json->IsObject()) return Fail(Text::Format(IDS_MAGISK_NO_RELEASE, L"JSON"));
    Release release;
    release.version = json->StringOr(L"tag_name");
    for (const Json::Value& asset : (*json)[L"assets"].Items()) {
        if (!IsReleaseApk(asset.StringOr(L"name"))) continue;
        release.url = asset.StringOr(L"browser_download_url");
        release.size = asset[L"size"].UInt().value_or(0);
        std::wstring digest = asset.StringOr(L"digest");  // "sha256:<hex>"
        if (digest.starts_with(L"sha256:")) release.sha256 = digest.substr(7);
        std::ranges::transform(release.sha256, release.sha256.begin(), [](wchar_t c) { return static_cast<wchar_t>(std::towlower(c)); });
        break;
    }
    // Only an APK from topjohnwu's own release on GitHub, with the digest GitHub keeps for it.
    if (release.url.empty() || !release.url.starts_with(L"https://github.com/topjohnwu/Magisk/releases/download/") || !release.size ||
        !IsHex64(release.sha256))
        return Fail(Text::Format(IDS_MAGISK_NO_RELEASE, release.version.empty() ? std::wstring(L"?") : release.version));
    return release;
}

Result<> Download(const Release& release, const ProgressFn& progress, const LogFn& log, std::stop_token stop) {
    if (const auto stored = Verified(); stored && stored->sha256 == release.sha256) return {};  // already here, unchanged
    std::error_code ec;
    const fs::path folder = Folder();
    fs::create_directories(folder, ec);
    const fs::path part = folder / L"Magisk.apk.part";
    if (auto r = Net::Download(release.url, part, release.size, release.sha256, 3, progress, log, stop); !r) return r;
    fs::rename(part, folder / kApkName, ec);
    if (ec) return Fail(ErrorText(Text::Format(IDS_CTX_WRITE, (folder / kApkName).wstring()), static_cast<unsigned long>(ec.value())));
    std::wofstream(folder / kInfoName) << release.version << L' ' << release.sha256;
    return {};
}

std::optional<Stored> Verified() {
    const fs::path folder = Folder();
    std::wifstream info(folder / kInfoName);
    Stored stored;
    if (!(info >> stored.version >> stored.sha256) || !IsHex64(stored.sha256)) return std::nullopt;
    stored.apk = folder / kApkName;
    auto actual = Net::HashFile(stored.apk, [](std::uint64_t, std::uint64_t) {}, {});
    if (!actual || *actual != stored.sha256) return std::nullopt;
    return stored;
}

}  // namespace WN::Core::Magisk
