// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "apk/Bundle.h"
#include "apk/AppManifest.h"
#include "resources/resource.h"
#include "support/Json.h"
#include "support/Text.h"
#include <algorithm>
#include <array>

namespace WN::Apk {
namespace {

constexpr char kManifest[] = "AndroidManifest.xml";
constexpr char kResources[] = "resources.arsc";
constexpr std::uint64_t kMaxManifest = 16ULL << 20, kMaxResources = 256ULL << 20;

// The ABIs of WSA's Android, best first. The ARM64 product has a 64-bit-only Android userspace.
// On x64, Android runs x86-64 and x86 natively and translates ARM code.
#if defined(_M_ARM64)
constexpr std::array<std::wstring_view, 1> kAbis = {L"arm64_v8a"};
constexpr std::array<std::wstring_view, 8> kOtherAbis = {
    L"armeabi_v7a", L"armeabi", L"x86_64", L"x86", L"mips", L"mips64", L"riscv64", L"loongarch64"
};
#else
constexpr std::array<std::wstring_view, 5> kAbis = {L"x86_64", L"x86", L"arm64_v8a", L"armeabi_v7a", L"armeabi"};
constexpr std::array<std::wstring_view, 4> kOtherAbis = {L"mips", L"mips64", L"riscv64", L"loongarch64"};
#endif

bool EndsWithNoCase(std::string_view text, std::string_view suffix) {
    if (text.size() < suffix.size()) return false;
    return std::equal(suffix.begin(), suffix.end(), text.end() - static_cast<std::ptrdiff_t>(suffix.size()),
                      [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
}

// A name Android accepts for a file of the installation ([A-Za-z0-9._-]).
std::wstring SafeName(std::wstring_view text) {
    std::wstring out;
    for (const wchar_t c : text) {
        const bool ok = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'.' || c == L'_' || c == L'-';
        out += ok ? c : L'_';
    }
    while (!out.empty() && out.front() == L'.') out.erase(out.begin());
    if (out.size() > 200) out.resize(200);
    return out;
}

// The ABI of a configuration split ("config.x86_64", "feature.config.arm64_v8a"), or empty.
std::wstring SplitAbi(const std::wstring& split) {
    const std::size_t at = split.rfind(L"config.");
    if (at == std::wstring::npos) return {};
    const std::wstring tail = split.substr(at + 7);
    for (const std::wstring_view abi : kAbis)
        if (tail == abi) return tail;
    for (const std::wstring_view abi : kOtherAbis)
        if (tail == abi) return tail;
    return {};
}

#if defined(_M_ARM64)
enum class NativeAbi { None, Other, Arm64 };

// Standalone and base APKs can carry native code without an ABI split name.
NativeAbi FindNativeAbi(const Zip& apk) {
    NativeAbi result = NativeAbi::None;
    for (const ZipEntry& entry : apk.Entries()) {
        std::string_view path = entry.name;
        if (!path.starts_with("lib/")) continue;
        path.remove_prefix(4);
        const auto slash = path.find('/');
        if (slash == std::string_view::npos || slash == 0) continue;
        const auto filename = path.substr(slash + 1);
        if (!filename.starts_with("lib") || !filename.ends_with(".so") ||
            filename.find('/') != std::string_view::npos) continue;
        if (path.substr(0, slash) == "arm64-v8a") return NativeAbi::Arm64;
        result = NativeAbi::Other;
    }
    return result;
}
#endif

struct Candidate {
    std::string entry;  // empty: the file
    ManifestInfo manifest;
    std::uint64_t size = 0;
    std::wstring arscLabel;
#if defined(_M_ARM64)
    NativeAbi nativeAbi = NativeAbi::None;
#endif
};

Result<Candidate> ReadApk(const Zip& apk, std::string entry, std::uint64_t size) {
    const ZipEntry* manifest = apk.Find(kManifest);
    if (!manifest) return Fail(Text::Get(IDS_APK_NO_MANIFEST));
    auto bytes = apk.Read(*manifest, kMaxManifest);
    if (!bytes) return std::unexpected(bytes.error());
    auto info = ParseManifest(*bytes);
    if (!info) return std::unexpected(info.error());
    Candidate c{std::move(entry), std::move(*info), size, {}};
#if defined(_M_ARM64)
    c.nativeAbi = FindNativeAbi(apk);
#endif
    // The app's name is the base APK's: a split's resources are not read.
    if (c.manifest.split.empty() && c.manifest.label.empty() && c.manifest.labelResource != 0) {
        if (const ZipEntry* resources = apk.Find(kResources)) {
            if (auto table = apk.Read(*resources, kMaxResources)) c.arscLabel = ResourceString(*table, c.manifest.labelResource);
        }
    }
    return c;
}

}  // namespace

std::uint64_t Bundle::TotalBytes() const {
    std::uint64_t total = 0;
    for (const Part& p : parts) total += p.size;
    return total;
}

std::size_t Bundle::ApkCount() const {
    return static_cast<std::size_t>(std::ranges::count_if(parts, [](const Part& p) { return !p.obb; }));
}

Result<Bundle> Bundle::Open(const std::filesystem::path& file) {
    auto zip = Zip::Open(file);
    if (!zip) return std::unexpected(zip.error());
    Bundle bundle;
    bundle.file = file;
    std::vector<Candidate> apks;
    std::wstring jsonLabel;
    struct Expansion {
        std::string entry;
        std::wstring name;
        std::uint64_t size = 0;
    };
    std::vector<Expansion> expansions;

    if (zip->Find(kManifest)) {
        // A plain APK.
        LARGE_INTEGER size{};
        WIN32_FILE_ATTRIBUTE_DATA attributes{};
        if (GetFileAttributesExW(file.c_str(), GetFileExInfoStandard, &attributes)) {
            size.LowPart = attributes.nFileSizeLow;
            size.HighPart = static_cast<LONG>(attributes.nFileSizeHigh);
        }
        auto apk = ReadApk(*zip, {}, static_cast<std::uint64_t>(size.QuadPart));
        if (!apk) return std::unexpected(apk.error());
        apks.push_back(std::move(*apk));
    } else {
        // A container: the APKs its manifest.json lists (.xapk), else those it holds (.apks).
        std::vector<const ZipEntry*> inner;
        if (const ZipEntry* json = zip->Find("manifest.json")) {
            auto text = zip->Read(*json, 4ULL << 20);
            if (!text) return std::unexpected(text.error());
            auto parsed = Json::Parse(std::string_view(reinterpret_cast<const char*>(text->data()), text->size()));
            if (parsed && parsed->IsObject()) {
                jsonLabel = parsed->StringOr(L"name");
                for (const Json::Value& split : (*parsed)[L"split_apks"].Items())
                    if (const ZipEntry* e = zip->Find(ToUtf8(split.StringOr(L"file")))) inner.push_back(e);
                for (const Json::Value& expansion : (*parsed)[L"expansions"].Items()) {
                    const std::wstring path = expansion.StringOr(L"file"), target = expansion.StringOr(L"install_path", path);
                    const ZipEntry* e = zip->Find(ToUtf8(path));
                    if (!e) continue;
                    const std::size_t slash = target.find_last_of(L"/\\");
                    expansions.push_back({e->name, SafeName(slash == std::wstring::npos ? target : target.substr(slash + 1)), e->size});
                }
            }
        }
        if (inner.empty()) {
            const bool bundletool = std::ranges::any_of(zip->Entries(), [](const ZipEntry& e) { return e.name.starts_with("splits/"); });
            for (const ZipEntry& e : zip->Entries()) {
                if (!EndsWithNoCase(e.name, ".apk")) continue;
                if (bundletool && !e.name.starts_with("splits/")) continue;  // standalones/, universal.apk
                if (!bundletool && e.name.find('/') != std::string::npos) continue;
                inner.push_back(&e);
            }
        }
        for (const ZipEntry* e : inner) {
            auto apk = Zip::OpenInside(*zip, *e);
            if (!apk) return std::unexpected(apk.error());
            auto candidate = ReadApk(*apk, e->name, e->size);
            if (!candidate) return Fail(FromUtf8(e->name) + L": " + candidate.error());
            apks.push_back(std::move(*candidate));
        }
        bundle.m_zip = std::move(*zip);
    }

    // One base APK; the splits of the same app, each name once; of the ABI splits only those of
    // the best ABI there is.
    const auto base = std::ranges::find_if(apks, [](const Candidate& c) { return c.manifest.split.empty(); });
    if (base == apks.end()) return Fail(Text::Get(IDS_APK_NO_BASE));
    const Candidate baseApk = *base;
    std::wstring abi;
    for (const std::wstring_view preferred : kAbis) {
        if (std::ranges::any_of(apks, [&](const Candidate& c) { return SplitAbi(c.manifest.split) == preferred; })) {
            abi = preferred;
            break;
        }
    }
    bundle.package = baseApk.manifest.package;
    bundle.versionName = baseApk.manifest.versionName;
    bundle.versionCode = baseApk.manifest.versionCode;
    bundle.label = !baseApk.manifest.label.empty() ? baseApk.manifest.label : !baseApk.arscLabel.empty() ? baseApk.arscLabel : jsonLabel;
    if (bundle.label.empty() || bundle.label.starts_with(L"@")) bundle.label = bundle.package;
    bundle.parts.push_back({false, L"base.apk", baseApk.entry, baseApk.size});
    std::vector<std::wstring> splits;
#if defined(_M_ARM64)
    bool hasNative = baseApk.nativeAbi != NativeAbi::None;
    bool hasArm64 = baseApk.nativeAbi == NativeAbi::Arm64;
#endif
    for (const Candidate& c : apks) {
        if (c.manifest.split.empty()) continue;
        if (c.manifest.package != bundle.package) return Fail(Text::Format(IDS_APK_OTHER_PACKAGE, FromUtf8(c.entry), c.manifest.package));
        const std::wstring splitAbi = SplitAbi(c.manifest.split);
#if defined(_M_ARM64)
        hasNative |= !splitAbi.empty() || c.nativeAbi != NativeAbi::None;
#endif
        if (!splitAbi.empty() && splitAbi != abi) continue;
        if (std::ranges::find(splits, c.manifest.split) != splits.end()) continue;
#if defined(_M_ARM64)
        hasArm64 |= c.nativeAbi == NativeAbi::Arm64 || (c.nativeAbi == NativeAbi::None && !splitAbi.empty());
#endif
        splits.push_back(c.manifest.split);
        bundle.parts.push_back({false, SafeName(L"split_" + c.manifest.split + L".apk"), c.entry, c.size});
    }
#if defined(_M_ARM64)
    if (hasNative && !hasArm64) return Fail(Text::Get(IDS_APK_NO_ARM64));
#endif
    std::vector<std::wstring> names;
    for (const Expansion& e : expansions) {
        if (e.name.empty() || std::ranges::find(names, e.name) != names.end()) continue;
        names.push_back(e.name);
        bundle.parts.push_back({true, e.name, e.entry, e.size});
    }
    return bundle;
}

Result<> Bundle::Copy(const Part& part, const std::function<bool(std::span<const std::uint8_t>)>& sink) const {
    if (m_zip) {
        const ZipEntry* entry = m_zip->Find(part.entry);
        if (!entry) return Fail(Text::Get(IDS_APK_BAD_ZIP));
        return m_zip->Copy(*entry, sink);
    }
    const FileHandle in(CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, FILE_FLAG_SEQUENTIAL_SCAN, nullptr));
    if (!in) return Fail(ErrorText(Text::Format(IDS_APK_CTX_READ, file.filename().wstring()), GetLastError()));
    std::vector<std::uint8_t> buffer(1u << 18);
    for (std::uint64_t done = 0; done < part.size;) {
        const DWORD want = static_cast<DWORD>(std::min<std::uint64_t>(part.size - done, buffer.size()));
        DWORD read = 0;
        if (!ReadFile(in.get(), buffer.data(), want, &read, nullptr) || read == 0)
            return Fail(ErrorText(Text::Format(IDS_APK_CTX_READ, file.filename().wstring()), GetLastError()));
        if (!sink(std::span<const std::uint8_t>(buffer.data(), read))) return Fail(Text::Get(IDS_CANCELED));
        done += read;
    }
    return {};
}

}  // namespace WN::Apk
