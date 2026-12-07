// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "install/Traces.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <Windows.h>
#include <ShlObj.h>
#include <ShObjIdl.h>
#include <wrl/client.h>
#include <algorithm>
#include <chrono>
#include <cwctype>
#include <format>
#include <optional>
#include <set>
#include <string>
#include <thread>
#include <vector>

namespace WN::Install {
namespace fs = std::filesystem;
using Microsoft::WRL::ComPtr;
namespace {

constexpr std::wstring_view kFamily = Config::kPackageFamily;
constexpr wchar_t kCurrentVersion[] = L"Software\\Microsoft\\Windows\\CurrentVersion";

bool SameChar(wchar_t a, wchar_t b) { return std::towlower(a) == std::towlower(b); }

bool Contains(std::wstring_view text, std::wstring_view part) {
    return !part.empty() && !std::ranges::search(text, part, SameChar).empty();
}

bool StartsWith(std::wstring_view text, std::wstring_view prefix) {
    return !prefix.empty() && text.size() >= prefix.size() && std::ranges::equal(text.substr(0, prefix.size()), prefix, SameChar);
}

fs::path KnownFolder(REFKNOWNFOLDERID id) {
    PWSTR raw = nullptr;
    fs::path path;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &raw))) path = raw;
    CoTaskMemFree(raw);
    return path;
}

// --- Registry (HKCU only) ---------------------------------------------------------------------

std::vector<std::wstring> SubKeys(const std::wstring& path) {
    std::vector<std::wstring> names;
    RegKey key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_ENUMERATE_SUB_KEYS, key.put()) != ERROR_SUCCESS) return names;
    wchar_t name[256];  // registry key names have at most 255 characters
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(std::size(name));
        const LSTATUS s = RegEnumKeyExW(key.get(), i, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (s == ERROR_NO_MORE_ITEMS) break;
        if (s == ERROR_SUCCESS) names.emplace_back(name, length);
    }
    return names;
}

// Collected before anything is deleted: deleting a value shifts the enumeration indexes.
std::vector<std::wstring> ValueNames(const std::wstring& path) {
    std::vector<std::wstring> names;
    RegKey key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_QUERY_VALUE, key.put()) != ERROR_SUCCESS) return names;
    DWORD longest = 0;
    if (RegQueryInfoKeyW(key.get(), nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, &longest, nullptr, nullptr, nullptr) !=
        ERROR_SUCCESS)
        return names;
    std::vector<wchar_t> name(longest + 1);
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(name.size());
        const LSTATUS s = RegEnumValueW(key.get(), i, name.data(), &length, nullptr, nullptr, nullptr, nullptr);
        if (s == ERROR_NO_MORE_ITEMS) break;
        if (s == ERROR_SUCCESS) names.emplace_back(name.data(), length);
    }
    return names;
}

std::wstring StringValue(const std::wstring& path, const wchar_t* name) {
    constexpr DWORD kFlags = RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ | RRF_NOEXPAND;
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, kFlags, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes < sizeof(wchar_t))
        return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, kFlags, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

class Cleaner {
public:
    explicit Cleaner(const LogFn& log) : m_log(log) {}

    void Key(const std::wstring& path) {
        const LSTATUS s = RegDeleteTreeW(HKEY_CURRENT_USER, path.c_str());
        if (s == ERROR_SUCCESS) {
            RegDeleteKeyW(HKEY_CURRENT_USER, path.c_str());  // RegDeleteTree normally takes the key itself too
            ++m_report.keys;
        } else if (s != ERROR_FILE_NOT_FOUND) {
            m_log(ErrorText(Text::Format(IDS_CTX_DELETE, L"HKCU\\" + path), static_cast<unsigned long>(s)));
        }
    }

    void Value(const std::wstring& path, const std::wstring& name) {
        RegKey key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_SET_VALUE, key.put()) != ERROR_SUCCESS) return;
        const LSTATUS s = RegDeleteValueW(key.get(), name.c_str());
        if (s == ERROR_SUCCESS) ++m_report.values;
        else if (s != ERROR_FILE_NOT_FOUND)
            m_log(ErrorText(Text::Format(IDS_CTX_DELETE, std::format(L"HKCU\\{}\\{}", path, name)), static_cast<unsigned long>(s)));
    }

    void KeysStartingWith(const std::wstring& parent, std::wstring_view prefix) {
        for (const auto& name : SubKeys(parent))
            if (StartsWith(name, prefix)) Key(parent + L"\\" + name);
    }

    void ValuesStartingWith(const std::wstring& key, std::wstring_view prefix) {
        for (const auto& name : ValueNames(key))
            if (StartsWith(name, prefix)) Value(key, name);
    }

    void Shortcut(const fs::path& lnk) {
        std::error_code ec;
        if (fs::remove(lnk, ec)) ++m_report.shortcuts;
        else if (ec) m_log(ErrorText(Text::Format(IDS_CTX_DELETE, lnk.wstring()), static_cast<unsigned long>(ec.value())));
    }

    [[nodiscard]] const TraceReport& Report() const { return m_report; }

private:
    const LogFn& m_log;
    TraceReport m_report;
};

// A shortcut that starts an Android app (WsaClient through the package's app execution alias) or
// a program of the install folder.
bool StartsWsa(const fs::path& lnk, std::wstring_view folderPrefix) {
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) ||
        FAILED(link.As(&file)) || FAILED(file->Load(lnk.c_str(), STGM_READ)))
        return false;
    wchar_t target[MAX_PATH * 2]{};
    wchar_t arguments[1024]{};
    // The raw path: the alias it points to is gone once the package is removed.
    if (link->GetPath(target, static_cast<int>(std::size(target)), nullptr, SLGP_RAWPATH) != S_OK) target[0] = 0;
    if (FAILED(link->GetArguments(arguments, static_cast<int>(std::size(arguments))))) arguments[0] = 0;
    const std::wstring_view path(target);
    return Contains(path, kFamily) || StartsWith(path, folderPrefix) ||
           (path.ends_with(L"\\WsaClient.exe") && Contains(arguments, L"wsa://"));
}

void RemoveShortcuts(Cleaner& clean, const fs::path& folder, bool recursive, std::wstring_view folderPrefix) {
    std::error_code ec;
    if (folder.empty() || !fs::is_directory(folder, ec)) return;
    std::vector<fs::path> found;
    auto consider = [&](const fs::directory_entry& entry) {
        std::error_code e;
        if (entry.is_regular_file(e) && _wcsicmp(entry.path().extension().c_str(), L".lnk") == 0 && StartsWsa(entry.path(), folderPrefix))
            found.push_back(entry.path());
    };
    const auto options = fs::directory_options::skip_permission_denied;
    if (recursive) {
        for (fs::recursive_directory_iterator it(folder, options, ec), end; !ec && it != end; it.increment(ec)) consider(*it);
    } else {
        for (fs::directory_iterator it(folder, options, ec), end; !ec && it != end; it.increment(ec)) consider(*it);
    }
    for (const auto& lnk : found) clean.Shortcut(lnk);
}

// Deletes the ProgIDs `ids` and the references to them in the per-user "Open with" lists of file
// types (`classKeys`: the subkeys of HKCU\Software\Classes).
void RemoveProgIds(Cleaner& clean, const std::vector<std::wstring>& classKeys, const std::set<std::wstring>& ids) {
    if (ids.empty()) return;
    const std::wstring classes = L"Software\\Classes";
    for (const auto& type : classKeys) {
        if (!type.starts_with(L'.')) continue;
        const std::wstring openWith = classes + L"\\" + type + L"\\OpenWithProgids";
        for (const auto& value : ValueNames(openWith))
            if (ids.contains(value)) clean.Value(openWith, value);
    }
    for (const auto& id : ids) clean.Key(classes + L"\\" + id);
}

// An Android package name ("com.example.app"): letters, digits and '_' in parts joined by dots.
// Anything else is no app of WSA's, and never becomes part of a path or a registry key.
bool IsPackageName(std::wstring_view name) {
    if (name.empty() || name.size() > 255 || name.front() == L'.' || name.back() == L'.' || name.find(L'.') == std::wstring_view::npos)
        return false;
    wchar_t previous = 0;
    for (const wchar_t c : name) {
        const bool allowed = (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'.';
        if (!allowed || (c == L'.' && previous == L'.')) return false;
        previous = c;
    }
    return true;
}

// The app a wsa.* ProgID opens: "...\<family>\WsaClient.exe" /launch wsa://<package> %1.
std::wstring LaunchedPackage(std::wstring_view command) {
    const std::size_t at = command.find(L"wsa://");
    if (at == std::wstring_view::npos || !Contains(command, kFamily)) return {};
    const std::wstring_view rest = command.substr(at + 6);
    return std::wstring(rest.substr(0, rest.find_first_of(L" \"/")));
}

// WsaClient's "Installed apps" entry of `package`: named after it, its icon in WSA's package data.
bool IsAndroidAppEntry(const std::wstring& key, const std::wstring& package) {
    return Contains(StringValue(key, L"DisplayIcon"), L"\\Packages\\" + std::wstring(kFamily) + L"\\") &&
           StringValue(key, L"AndroidPackageName") == package;
}

// --- Android apps kept out of Windows (#51) ----------------------------------------------------

// Set next to SystemComponent=1 in an "Installed apps" entry that WSA-Next hid: only those are shown again.
constexpr wchar_t kHiddenMarker[] = L"WsaNextHidden";
// The RegisteredApplications values of hidden apps, by their names, meanwhile.
constexpr wchar_t kHiddenRegistrations[] = L"Software\\KVC\\WSA-Next\\HiddenRegisteredApps";
constexpr wchar_t kRegisteredApplications[] = L"Software\\RegisteredApplications";

std::optional<DWORD> DwordValue(const std::wstring& path, const wchar_t* name) {
    DWORD value = 0;
    DWORD bytes = sizeof value;
    if (RegGetValueW(HKEY_CURRENT_USER, path.c_str(), name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS) return std::nullopt;
    return value;
}

bool SetString(const wchar_t* path, const std::wstring& name, const std::wstring& value) {
    const auto bytes = static_cast<DWORD>((value.size() + 1) * sizeof(wchar_t));
    return RegSetKeyValueW(HKEY_CURRENT_USER, path, name.c_str(), REG_SZ, value.c_str(), bytes) == ERROR_SUCCESS;
}

// The "Installed apps" entries of Android apps: their package names.
std::set<std::wstring> AndroidAppEntries() {
    std::set<std::wstring> apps;
    const std::wstring uninstall = std::wstring(kCurrentVersion) + L"\\Uninstall";
    for (const auto& name : SubKeys(uninstall))
        if (IsPackageName(name) && IsAndroidAppEntry(uninstall + L"\\" + name, name)) apps.insert(name);
    return apps;
}

}  // namespace

TraceReport RemoveTraces(const fs::path& folder, const LogFn& log) {
    Cleaner clean(log);
    const std::wstring cv = kCurrentVersion;
    const std::wstring family(kFamily);
    const std::wstring appPrefix = family + L"!";  // application user model IDs of the package
    std::wstring folderPrefix;
    if (!folder.empty()) {
        folderPrefix = folder.lexically_normal().wstring();
        if (!folderPrefix.ends_with(L'\\')) folderPrefix += L'\\';
    }

    // Android apps in "Installed apps": the entries whose icon lives in WSA's package data. Their
    // RegisteredApplications values point to the entries' Capabilities.
    const std::wstring uninstall = cv + L"\\Uninstall";
    std::set<std::wstring> apps;
    for (const auto& name : SubKeys(uninstall))
        if (Contains(StringValue(uninstall + L"\\" + name, L"DisplayIcon"), L"\\Packages\\" + family + L"\\")) apps.insert(name);
    const std::wstring registered = L"Software\\RegisteredApplications";
    const std::wstring capabilitiesPrefix = uninstall + L"\\";
    for (const auto& name : ValueNames(registered)) {
        const std::wstring target = StringValue(registered, name.c_str());
        if (!StartsWith(target, capabilitiesPrefix)) continue;
        const std::wstring app = target.substr(capabilitiesPrefix.size(), target.find(L'\\', capabilitiesPrefix.size()) - capabilitiesPrefix.size());
        if (apps.contains(app)) clean.Value(registered, name);
    }
    for (const auto& app : apps) clean.Key(uninstall + L"\\" + app);

    // File and link associations: ProgIDs "wsa.<hash>" that open an Android app, and the references
    // to them in the per-user "Open with" lists of file types.
    const std::wstring classes = L"Software\\Classes";
    const auto classKeys = SubKeys(classes);
    std::set<std::wstring> progIds;
    for (const auto& name : classKeys)
        if (StartsWith(name, L"wsa.") && Contains(StringValue(classes + L"\\" + name + L"\\Shell\\Open\\Command", nullptr), family))
            progIds.insert(name);
    RemoveProgIds(clean, classKeys, progIds);

    // Per-app records named after the package: notifications, Start tiles, window sizes, background
    // access, privacy consent (and the consent of the install folder's executables).
    clean.KeysStartingWith(cv + L"\\Notifications\\Settings", appPrefix);
    clean.KeysStartingWith(cv + L"\\Start\\TileProperties", L"P~" + appPrefix);
    clean.KeysStartingWith(L"Software\\Microsoft\\Phone\\ShellUI\\WindowSizing", appPrefix);
    clean.Key(cv + L"\\BackgroundAccessApplications\\" + family);
    const std::wstring consent = cv + L"\\CapabilityAccessManager\\ConsentStore";
    std::wstring consentPrefix = folderPrefix;  // "C:#Program Files#WSA-Next#..."
    std::ranges::replace(consentPrefix, L'\\', L'#');
    for (const auto& capability : SubKeys(consent)) {
        clean.Key(consent + L"\\" + capability + L"\\" + family);
        clean.KeysStartingWith(consent + L"\\" + capability + L"\\NonPackaged", consentPrefix);
    }

    // WsaClient's App Paths entry (written for the package's app execution alias).
    const std::wstring appPath = cv + L"\\App Paths\\WsaClient.exe";
    if (Contains(StringValue(appPath, nullptr), family)) clean.Key(appPath);

    // Windows' caches keyed by the install folder or the package: executable names and versions,
    // the program compatibility assistant, taskbar usage, the compiled resources of resources.pri
    // ("C:%5CProgram Files%5CWSA-Next%5Cresources.pri").
    clean.ValuesStartingWith(L"Software\\Classes\\Local Settings\\Software\\Microsoft\\Windows\\Shell\\MuiCache", folderPrefix);
    clean.ValuesStartingWith(L"Software\\Microsoft\\Windows NT\\CurrentVersion\\AppCompatFlags\\Compatibility Assistant\\Store", folderPrefix);
    const std::wstring usage = cv + L"\\Explorer\\FeatureUsage";
    for (const auto& kind : SubKeys(usage)) {
        clean.ValuesStartingWith(usage + L"\\" + kind, folderPrefix);
        clean.ValuesStartingWith(usage + L"\\" + kind, appPrefix);
    }
    std::wstring mrtPrefix;
    for (wchar_t c : folderPrefix) mrtPrefix += c == L'\\' ? std::wstring(L"%5C") : std::wstring(1, c);
    clean.KeysStartingWith(L"Software\\Classes\\Local Settings\\MrtCache", mrtPrefix);

    // What WSA-Next kept out of Windows for these apps (#51): their shortcuts and Default apps values.
    RemoveShortcuts(clean, HiddenShortcutsFolder(), false, folderPrefix);
    clean.Key(kHiddenRegistrations);

    // Shortcuts: Start menu, desktop, taskbar pins.
    RemoveShortcuts(clean, KnownFolder(FOLDERID_Programs), true, folderPrefix);
    RemoveShortcuts(clean, KnownFolder(FOLDERID_Desktop), false, folderPrefix);
    RemoveShortcuts(clean, KnownFolder(FOLDERID_UserPinned), true, folderPrefix);
    // The folder of Android apps (#53), once nothing else is in it.
    if (const fs::path appsFolder = AppsStartMenuFolder(); !appsFolder.empty()) {
        std::error_code ec;
        if (fs::remove(appsFolder, ec)) SHChangeNotify(SHCNE_RMDIR, SHCNF_PATHW, appsFolder.c_str(), nullptr);
    }

    const TraceReport& report = clean.Report();
    if (report.shortcuts || report.keys || report.values) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return report;
}

fs::path PackageDataFolder() {
    const fs::path local = KnownFolder(FOLDERID_LocalAppData);
    return local.empty() ? fs::path() : local / L"Packages" / kFamily;
}

std::vector<std::wstring> AndroidAppTraces() {
    std::set<std::wstring> packages;
    const std::wstring uninstall = std::wstring(kCurrentVersion) + L"\\Uninstall";
    for (const auto& name : SubKeys(uninstall))
        if (IsPackageName(name) && IsAndroidAppEntry(uninstall + L"\\" + name, name)) packages.insert(name);
    const std::wstring classes = L"Software\\Classes";
    for (const auto& name : SubKeys(classes)) {
        if (!StartsWith(name, L"wsa.")) continue;
        std::wstring package = LaunchedPackage(StringValue(classes + L"\\" + name + L"\\Shell\\Open\\Command", nullptr));
        if (IsPackageName(package)) packages.insert(std::move(package));
    }
    // "<package>.ico" in LocalState: WsaClient's icon of every app it lists.
    if (const fs::path data = PackageDataFolder(); !data.empty()) {
        std::error_code ec;
        for (fs::directory_iterator it(data / L"LocalState", fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
             it.increment(ec)) {
            std::error_code e;
            if (!it->is_regular_file(e) || _wcsicmp(it->path().extension().c_str(), L".ico") != 0) continue;
            std::wstring package = it->path().stem().wstring();
            if (IsPackageName(package)) packages.insert(std::move(package));
        }
    }
    return {packages.begin(), packages.end()};
}

void RemoveAndroidAppTraces(const std::wstring& package) {
    if (!IsPackageName(package)) return;
    const LogFn quiet = [](std::wstring) {};  // best effort: what stays is tried again next time
    Cleaner clean(quiet);
    const std::wstring cv = kCurrentVersion;
    const std::wstring family(kFamily);
    const std::wstring entry = cv + L"\\Uninstall\\" + package;
    if (IsAndroidAppEntry(entry, package)) {
        const std::wstring registered = L"Software\\RegisteredApplications";
        const std::wstring capabilities = entry + L"\\Capabilities";
        for (const auto& name : ValueNames(registered))
            if (_wcsicmp(StringValue(registered, name.c_str()).c_str(), capabilities.c_str()) == 0) clean.Value(registered, name);
        clean.Key(entry);
    }
    const std::wstring classes = L"Software\\Classes";
    const auto classKeys = SubKeys(classes);
    std::set<std::wstring> progIds;
    for (const auto& name : classKeys)
        if (StartsWith(name, L"wsa.") && LaunchedPackage(StringValue(classes + L"\\" + name + L"\\Shell\\Open\\Command", nullptr)) == package)
            progIds.insert(name);
    RemoveProgIds(clean, classKeys, progIds);
    clean.Key(cv + L"\\Notifications\\Settings\\" + family + L"!" + package);
    // Its Default apps registration, if WSA-Next keeps it while Android apps stay out of Windows.
    for (const auto& name : ValueNames(kHiddenRegistrations))
        if (_wcsicmp(StringValue(kHiddenRegistrations, name.c_str()).c_str(), (entry + L"\\Capabilities").c_str()) == 0)
            clean.Value(kHiddenRegistrations, name);
    // Its icons: "<package>.ico" and ".png", and the jump list icons in "<package>\".
    if (const fs::path data = PackageDataFolder(); !data.empty()) {
        const fs::path local = data / L"LocalState";
        std::error_code ec;
        fs::remove(local / (package + L".ico"), ec);
        fs::remove(local / (package + L".png"), ec);
        fs::remove_all(local / package, ec);
    }
    const TraceReport& report = clean.Report();
    if (report.keys || report.values) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
}

fs::path HiddenShortcutsFolder() {
    const fs::path local = KnownFolder(FOLDERID_LocalAppData);
    return local.empty() ? fs::path() : local / L"WSA-Next" / L"Hidden apps";
}

bool IsAppsFolderName(std::wstring_view name) {
    if (name.empty() || name.size() > 80 || name == L"." || name == L".." || name.back() == L'.' || name.back() == L' ' ||
        name.front() == L' ')
        return false;
    if (!std::ranges::none_of(name, [](wchar_t c) { return c < 32 || std::wstring_view(L"\\/:*?\"<>|").find(c) != std::wstring_view::npos; }))
        return false;
    // Never the Startup folder: what is in it starts with every logon.
    const fs::path programs = KnownFolder(FOLDERID_Programs), startup = KnownFolder(FOLDERID_Startup);
    return programs.empty() || startup.empty() ||
           _wcsicmp((programs / name).lexically_normal().c_str(), startup.lexically_normal().c_str()) != 0;
}

fs::path AppsStartMenuFolder() {
    const std::wstring name = Settings::Read(Config::kAppsFolderSetting);
    if (!IsAppsFolderName(name)) return {};
    const fs::path programs = KnownFolder(FOLDERID_Programs);
    return programs.empty() ? fs::path() : programs / name;
}

unsigned HideAndroidAppEntries(bool hide) {
    unsigned changed = 0;
    const std::wstring uninstall = std::wstring(kCurrentVersion) + L"\\Uninstall";
    const auto apps = AndroidAppEntries();
    for (const auto& app : apps) {
        const std::wstring entry = uninstall + L"\\" + app;
        // Hidden: whoever hid it, it stays as it is. Shown again: only what WSA-Next hid.
        if (hide ? DwordValue(entry, L"SystemComponent") == 1u : DwordValue(entry, kHiddenMarker) != 1u) continue;
        RegKey key;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, entry.c_str(), 0, KEY_SET_VALUE, key.put()) != ERROR_SUCCESS) continue;
        if (hide) {
            const DWORD one = 1;
            if (RegSetValueExW(key.get(), L"SystemComponent", 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof one) != ERROR_SUCCESS)
                continue;
            RegSetValueExW(key.get(), kHiddenMarker, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&one), sizeof one);
        } else {
            RegDeleteValueW(key.get(), L"SystemComponent");
            RegDeleteValueW(key.get(), kHiddenMarker);
        }
        ++changed;
    }
    if (hide) {
        // Default apps: the values that point to these entries' Capabilities, kept before they go.
        const std::wstring prefix = uninstall + L"\\";
        for (const auto& name : ValueNames(kRegisteredApplications)) {
            const std::wstring target = StringValue(kRegisteredApplications, name.c_str());
            if (!StartsWith(target, prefix)) continue;
            const std::wstring app = target.substr(prefix.size(), target.find(L'\\', prefix.size()) - prefix.size());
            if (!apps.contains(app) || !SetString(kHiddenRegistrations, name, target)) continue;
            if (RegDeleteKeyValueW(HKEY_CURRENT_USER, kRegisteredApplications, name.c_str()) == ERROR_SUCCESS) ++changed;
        }
    } else {
        for (const auto& name : ValueNames(kHiddenRegistrations)) {
            const std::wstring target = StringValue(kHiddenRegistrations, name.c_str());
            // Only for an entry that is still there: its app may have gone meanwhile.
            RegKey capabilities;
            const bool present =
                !target.empty() && RegOpenKeyExW(HKEY_CURRENT_USER, target.c_str(), 0, KEY_QUERY_VALUE, capabilities.put()) == ERROR_SUCCESS;
            const bool restored = present && SetString(kRegisteredApplications, name, target);
            if (restored) ++changed;
            if (restored || !present) RegDeleteKeyValueW(HKEY_CURRENT_USER, kHiddenRegistrations, name.c_str());
        }
    }
    if (changed) SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    return changed;
}

namespace {

constexpr wchar_t kSettingsArguments[] = L"/launch wsa://com.android.settings";
// PKEY_AppUserModel_ID ({9F4C2855-9F79-4B39-A8D0-E1D42DE1D5F3}, 5), without linking propsys.lib.
constexpr PROPERTYKEY kAppUserModelId = {{0x9F4C2855, 0x9F79, 0x4B39, {0xA8, 0xD0, 0xE1, 0xD4, 0x2D, 0xE1, 0xD5, 0xF3}}, 5};

// This user's Start menu shortcuts that start Android's Settings (whatever their name: it follows
// the language WSA-Next ran in when it made them), also in the folder of Android apps (#53).
std::vector<fs::path> AndroidSettingsShortcuts() {
    std::vector<fs::path> found;
    for (const fs::path& folder : {KnownFolder(FOLDERID_Programs), AppsStartMenuFolder()}) {
        std::error_code ec;
        if (folder.empty() || !fs::is_directory(folder, ec)) continue;
        for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
            if (_wcsicmp(it->path().extension().c_str(), L".lnk") != 0) continue;
            ComPtr<IShellLinkW> link;
            ComPtr<IPersistFile> file;
            if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) ||
                FAILED(link.As(&file)) || FAILED(file->Load(it->path().c_str(), STGM_READ)))
                continue;
            wchar_t arguments[1024]{};
            if (SUCCEEDED(link->GetArguments(arguments, static_cast<int>(std::size(arguments)))) && _wcsicmp(arguments, kSettingsArguments) == 0)
                found.push_back(it->path());
        }
    }
    return found;
}

}  // namespace

Result<> CreateAndroidSettingsShortcut(const std::wstring& name, const fs::path& iconFile, int iconIndex) {
    const fs::path local = KnownFolder(FOLDERID_LocalAppData);
    const fs::path programs = KnownFolder(FOLDERID_Programs);
    if (local.empty() || programs.empty()) return Fail(Text::Get(IDS_UNKNOWN_ERROR));
    // The same form as WsaClient's own shortcuts: the package's execution alias, "/launch
    // wsa://<package>", and the package name as AppUserModelID, so that the Settings window groups
    // with its entry on the taskbar and can be pinned.
    const fs::path client = local / L"Microsoft\\WindowsApps" / kFamily / L"WsaClient.exe";
    for (const auto& old : AndroidSettingsShortcuts()) {  // one entry, in the current language
        std::error_code ec;
        fs::remove(old, ec);
    }
    ComPtr<IShellLinkW> link;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = link->SetPath(client.c_str());
    if (SUCCEEDED(hr)) hr = link->SetArguments(kSettingsArguments);
    if (SUCCEEDED(hr)) hr = link->SetIconLocation(iconFile.c_str(), iconIndex);
    if (SUCCEEDED(hr)) hr = link->SetDescription(name.c_str());
    ComPtr<IPropertyStore> store;
    if (SUCCEEDED(hr)) hr = link.As(&store);
    if (SUCCEEDED(hr)) {
        PROPVARIANT id;
        PropVariantInit(&id);
        id.vt = VT_LPWSTR;
        id.pwszVal = const_cast<wchar_t*>(L"com.android.settings");
        hr = store->SetValue(kAppUserModelId, id);  // not cleared: the string is not ours to free
        if (SUCCEEDED(hr)) hr = store->Commit();
    }
    ComPtr<IPersistFile> file;
    const fs::path lnk = programs / (name + L".lnk");
    if (SUCCEEDED(hr)) hr = link.As(&file);
    if (SUCCEEDED(hr)) hr = file->Save(lnk.c_str(), TRUE);
    if (FAILED(hr)) return Fail(ErrorText(lnk.wstring(), static_cast<unsigned long>(hr)));
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, lnk.c_str(), nullptr);
    return {};
}

void RemoveAndroidSettingsShortcut() {
    for (const auto& lnk : AndroidSettingsShortcuts()) {
        std::error_code ec;
        if (fs::remove(lnk, ec)) SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk.c_str(), nullptr);
    }
}

// --- "Send to > Android app" (#93) ----------------------------------------------------------------

namespace {

constexpr wchar_t kShareArguments[] = L"share";

// This user's "Send to" shortcuts that run WSA-Next.exe share (whatever their name: it follows the
// language WSA-Next ran in when it made them).
std::vector<fs::path> SendToShortcuts() {
    std::vector<fs::path> found;
    const fs::path folder = KnownFolder(FOLDERID_SendTo);
    std::error_code ec;
    if (folder.empty() || !fs::is_directory(folder, ec)) return found;
    for (fs::directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end; it.increment(ec)) {
        if (_wcsicmp(it->path().extension().c_str(), L".lnk") != 0) continue;
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()))) ||
            FAILED(link.As(&file)) || FAILED(file->Load(it->path().c_str(), STGM_READ)))
            continue;
        wchar_t target[MAX_PATH]{}, arguments[256]{};
        if (SUCCEEDED(link->GetPath(target, MAX_PATH, nullptr, SLGP_RAWPATH)) &&
            _wcsicmp(fs::path(target).filename().c_str(), Config::kExeName) == 0 &&
            SUCCEEDED(link->GetArguments(arguments, static_cast<int>(std::size(arguments)))) && _wcsicmp(arguments, kShareArguments) == 0)
            found.push_back(it->path());
    }
    return found;
}

}  // namespace

Result<> CreateSendToShortcut(const std::wstring& name, const fs::path& exe) {
    const fs::path sendTo = KnownFolder(FOLDERID_SendTo);
    if (sendTo.empty() || name.empty()) return Fail(Text::Get(IDS_UNKNOWN_ERROR));
    std::wstring fileName = name;  // a translation may hold a character file names cannot
    for (wchar_t& c : fileName)
        if (c < 32 || std::wstring_view(L"\\/:*?\"<>|").find(c) != std::wstring_view::npos) c = L' ';
    for (const auto& old : SendToShortcuts()) {  // one entry, in the current language
        std::error_code ec;
        fs::remove(old, ec);
    }
    ComPtr<IShellLinkW> link;
    HRESULT hr = CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(link.GetAddressOf()));
    if (SUCCEEDED(hr)) hr = link->SetPath(exe.c_str());
    if (SUCCEEDED(hr)) hr = link->SetArguments(kShareArguments);  // Explorer adds the selected files
    if (SUCCEEDED(hr)) hr = link->SetIconLocation(exe.c_str(), 1);  // the Android icon
    if (SUCCEEDED(hr)) hr = link->SetDescription(name.c_str());
    ComPtr<IPersistFile> file;
    const fs::path lnk = sendTo / (fileName + L".lnk");
    if (SUCCEEDED(hr)) hr = link.As(&file);
    if (SUCCEEDED(hr)) hr = file->Save(lnk.c_str(), TRUE);
    if (FAILED(hr)) return Fail(ErrorText(lnk.wstring(), static_cast<unsigned long>(hr)));
    SHChangeNotify(SHCNE_CREATE, SHCNF_PATHW, lnk.c_str(), nullptr);
    return {};
}

void RemoveSendToShortcut() {
    for (const auto& lnk : SendToShortcuts()) {
        std::error_code ec;
        if (fs::remove(lnk, ec)) SHChangeNotify(SHCNE_DELETE, SHCNF_PATHW, lnk.c_str(), nullptr);
    }
}

std::uint64_t FolderSize(const fs::path& folder) {
    std::uint64_t total = 0;
    std::error_code ec;
    for (fs::recursive_directory_iterator it(folder, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        std::error_code e;
        if (it->is_regular_file(e)) total += it->file_size(e);
    }
    return total;
}

Result<> DeleteWithRetry(const fs::path& path, int seconds) {
    std::error_code ec;
    for (int attempt = 0;; ++attempt) {
        ec.clear();
        if (!fs::exists(fs::symlink_status(path, ec))) return {};
        fs::remove_all(path, ec);
        if (!ec) return {};
        if (attempt >= seconds) break;
        std::this_thread::sleep_for(std::chrono::seconds(1));
    }
    return Fail(ErrorText(Text::Format(IDS_CTX_DELETE, path.wstring()), static_cast<unsigned long>(ec.value())));
}

}  // namespace WN::Install
