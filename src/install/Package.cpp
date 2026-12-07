// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "install/Package.h"
#include "host/AdbRelay.h"
#include "host/Guest.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <Windows.h>
#include <ShlObj.h>
#include <RestartManager.h>
#include <algorithm>
#pragma comment(lib, "rstrtmgr.lib")
#include <sddl.h>
#include <shellapi.h>
#include <intrin.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Management.Core.h>
#include <winrt/Windows.Management.Deployment.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.System.h>
#include <format>
#include <fstream>
#include <iterator>
#include <regex>
#include <sstream>
#include <vector>

#pragma comment(lib, "windowsapp.lib")

namespace WN::Install {
namespace fs = std::filesystem;
using namespace winrt::Windows::Management::Deployment;
using winrt::Windows::Foundation::Uri;
namespace {

// The architecture of the dependency packages (VCLibs, UI.Xaml): that of this build and its release.
#if defined(_M_ARM64)
constexpr auto kDependencyArch = winrt::Windows::System::ProcessorArchitecture::Arm64;
#else
constexpr auto kDependencyArch = winrt::Windows::System::ProcessorArchitecture::X64;
#endif

std::wstring VersionText(const winrt::Windows::ApplicationModel::PackageVersion& v) {
    return std::format(L"{}.{}.{}.{}", v.Major, v.Minor, v.Build, v.Revision);
}

// "1.2.3.4" -> comparable 64-bit value
std::uint64_t VersionKey(std::wstring_view text) {
    std::uint64_t key = 0;
    int parts = 0;
    std::size_t pos = 0;
    while (parts < 4) {
        std::uint64_t n = 0;
        while (pos < text.size() && text[pos] >= L'0' && text[pos] <= L'9') n = n * 10 + static_cast<std::uint64_t>(text[pos++] - L'0');
        key = (key << 16) | (n & 0xFFFF);
        ++parts;
        if (pos >= text.size() || text[pos] != L'.') break;
        ++pos;
    }
    return key << (16 * (4 - parts));
}

// Waits for a deployment operation and turns its failure into an error with the system's text.
Result<> Await(const winrt::Windows::Foundation::IAsyncOperationWithProgress<DeploymentResult, DeploymentProgress>& op,
               std::wstring_view what) {
    try {
        const DeploymentResult result = op.get();
        if (FAILED(result.ExtendedErrorCode())) {
            std::wstring text = std::wstring(result.ErrorText());
            return Fail(std::format(L"{}: {} (0x{:08X})", what, text, static_cast<unsigned>(result.ExtendedErrorCode())));
        }
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(std::format(L"{}: {} (0x{:08X})", what, std::wstring(e.message()), static_cast<unsigned>(e.code())));
    }
}

struct Dependency {
    std::wstring name, minVersion;
};

std::vector<Dependency> ReadDependencies(const fs::path& manifest) {
    std::ifstream in(manifest, std::ios::binary);
    std::stringstream buffer;
    buffer << in.rdbuf();
    const std::wstring xml = FromUtf8(buffer.str());
    std::vector<Dependency> out;
    const std::wregex dep(LR"rx(<PackageDependency\s+[^>]*Name="([^"]+)"[^>]*MinVersion="([^"]+)")rx");
    for (std::wsregex_iterator it(xml.begin(), xml.end(), dep), end; it != end; ++it) out.push_back({(*it)[1].str(), (*it)[2].str()});
    return out;
}

}  // namespace

std::optional<PackageInfo> FindWsa() {
    try {
        PackageManager manager;
        for (const auto& package : manager.FindPackagesForUser(L"")) {
            if (package.Id().FamilyName() != Config::kPackageFamily) continue;
            PackageInfo info;
            info.fullName = package.Id().FullName();
            info.version = VersionText(package.Id().Version());
            info.developmentMode = package.IsDevelopmentMode();
            try {
                info.location = std::wstring(package.InstalledLocation().Path());
            } catch (const winrt::hresult_error&) {
                // Registered from a folder that is gone: Windows keeps such a registration with an
                // empty install location. It is still WSA's registration (an empty location).
            }
            return info;
        }
    } catch (const winrt::hresult_error&) {
    }
    return std::nullopt;
}

namespace {

// The current user's SID as text ("S-1-5-21-...").
std::wstring CurrentUserSid() {
    HANDLE token = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) return {};
    const KernelHandle owned(token);
    DWORD size = 0;
    GetTokenInformation(token, TokenUser, nullptr, 0, &size);
    std::vector<std::byte> buffer(size);
    if (!size || !GetTokenInformation(token, TokenUser, buffer.data(), size, &size)) return {};
    PWSTR text = nullptr;
    if (!ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buffer.data())->User.Sid, &text)) return {};
    std::wstring sid(text);
    LocalFree(text);
    return sid;
}

// The account name of a SID ("Marek"); the SID itself when it has none.
std::wstring AccountName(const std::wstring& sidText) {
    PSID sid = nullptr;
    if (!ConvertStringSidToSidW(sidText.c_str(), &sid)) return sidText;
    wchar_t name[256]{}, domain[256]{};
    DWORD nameSize = 256, domainSize = 256;
    SID_NAME_USE use{};
    const bool found = LookupAccountSidW(nullptr, sid, name, &nameSize, domain, &domainSize, &use);
    LocalFree(sid);
    return found ? std::wstring(name) : sidText;
}

}  // namespace

std::optional<OtherRegistration> FindWsaOfOtherUser() {
    try {
        PackageManager manager;
        const std::wstring self = CurrentUserSid();
        std::optional<OtherRegistration> other;
        for (const auto& package : manager.FindPackages(Config::kPackageFamily)) {  // every user's
            for (const auto& user : manager.FindUsers(package.Id().FullName())) {
                const std::wstring sid(user.UserSecurityId());
                if (_wcsicmp(sid.c_str(), self.c_str()) == 0) return std::nullopt;  // the current user's too
                if (!other) {
                    std::wstring location;
                    try {
                        location = std::wstring(package.InstalledLocation().Path());
                    } catch (const winrt::hresult_error&) {
                    }
                    other = OtherRegistration{AccountName(sid), location};
                }
            }
        }
        return other;
    } catch (const winrt::hresult_error&) {
        return std::nullopt;  // not an administrator: Windows lists only the current user's packages
    }
}

Result<> InstallDependencies(const fs::path& folder, const LogFn& log) {
    PackageManager manager;
    for (const Dependency& dep : ReadDependencies(folder / Config::kPackageManifest)) {
        std::wstring installed;
        try {
            for (const auto& p : manager.FindPackagesForUser(L"")) {
                if (p.Id().Name() != dep.name || p.Id().Architecture() != kDependencyArch) continue;
                const std::wstring v = VersionText(p.Id().Version());
                if (VersionKey(v) > VersionKey(installed)) installed = v;
            }
        } catch (const winrt::hresult_error&) {
        }
        if (!installed.empty() && VersionKey(installed) >= VersionKey(dep.minVersion)) {
            log(Text::Format(IDS_LOG_DEP_OK, dep.name, installed));
            continue;
        }
        const fs::path appx = folder / std::format(L"{}_{}.appx", dep.name, Config::kArch);
        if (!fs::exists(appx)) return Fail(Text::Format(IDS_DEP_MISSING, dep.name, dep.minVersion));
        log(Text::Format(IDS_LOG_DEP_INSTALL, dep.name, dep.minVersion));
        auto r = Await(manager.AddPackageAsync(Uri(appx.wstring()), nullptr,
                                               DeploymentOptions::ForceApplicationShutdown | DeploymentOptions::ForceUpdateFromAnyVersion),
                       dep.name);
        if (!r) return r;
    }
    return {};
}

Result<> Register(const fs::path& folder, const LogFn& log) {
    PackageManager manager;
    const fs::path manifest = folder / Config::kPackageManifest;
    log(Text::Format(IDS_LOG_REGISTER, manifest.wstring()));
    return Await(manager.RegisterPackageAsync(Uri(manifest.wstring()), nullptr,
                                              DeploymentOptions::DevelopmentMode | DeploymentOptions::ForceApplicationShutdown |
                                                  DeploymentOptions::ForceUpdateFromAnyVersion),
                 Text::Get(IDS_CTX_REGISTER));
}

Result<> Unregister(const PackageInfo& package, bool keepData) {
    PackageManager manager;
    return Await(manager.RemovePackageAsync(package.fullName, keepData ? RemovalOptions::PreserveApplicationData : RemovalOptions::None),
                 Text::Get(IDS_CTX_UNREGISTER));
}

std::vector<std::wstring> OtherDevelopmentPackages() {
    std::vector<std::wstring> names;
    try {
        PackageManager manager;
        for (const auto& package : manager.FindPackagesForUser(L""))
            if (package.IsDevelopmentMode() && package.Id().FamilyName() != Config::kPackageFamily) names.emplace_back(package.Id().Name());
    } catch (const winrt::hresult_error&) {
    }
    return names;
}

namespace {

// WSA's own way of shutting Android down: "WsaClient /shutdown", through the package's app
// execution alias. Started as a plain file, WsaClient runs outside the package and does not find
// the DLLs of the package root (gfxstream_backend.dll) - Windows then shows "system error" instead
// of shutting anything down. No alias: WSA is not registered. Returns the WsaClient process.
fs::path WsaClientAlias() {
    PWSTR local = nullptr;
    fs::path client;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)))
        client = fs::path(local) / L"Microsoft" / L"WindowsApps" / Config::kPackageFamily / L"WsaClient.exe";
    CoTaskMemFree(local);
    std::error_code ec;
    if (client.empty() || !fs::exists(fs::symlink_status(client, ec))) return {};
    return client;
}

KernelHandle StartShutdown(const fs::path& folder) {
    const fs::path client = WsaClientAlias();
    if (client.empty()) return {};
    std::error_code ec;
    std::wstring command = std::format(L"\"{}\" /shutdown", client.wstring());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    const wchar_t* directory = !folder.empty() && fs::is_directory(folder, ec) ? folder.c_str() : nullptr;
    if (!CreateProcessW(client.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, directory, &si, &pi)) return {};
    CloseHandle(pi.hThread);
    return KernelHandle(pi.hProcess);
}

}  // namespace

void CancelPendingDeletions(const fs::path& folder) {
    constexpr wchar_t kKey[] = L"SYSTEM\\CurrentControlSet\\Control\\Session Manager";
    constexpr wchar_t kValue[] = L"PendingFileRenameOperations";
    HKEY key = nullptr;
    if (RegOpenKeyExW(HKEY_LOCAL_MACHINE, kKey, 0, KEY_QUERY_VALUE | KEY_SET_VALUE, &key) != ERROR_SUCCESS) return;
    DWORD type = 0, size = 0;
    if (RegQueryValueExW(key, kValue, nullptr, &type, nullptr, &size) != ERROR_SUCCESS || type != REG_MULTI_SZ || size < sizeof(wchar_t)) {
        RegCloseKey(key);
        return;
    }
    std::wstring data(size / sizeof(wchar_t), L'\0');
    if (RegQueryValueExW(key, kValue, nullptr, &type, reinterpret_cast<BYTE*>(data.data()), &size) != ERROR_SUCCESS) {
        RegCloseKey(key);
        return;
    }
    data.resize(size / sizeof(wchar_t));
    std::error_code ec;
    std::wstring prefix = fs::absolute(folder, ec).lexically_normal().wstring();
    while (!prefix.empty() && (prefix.back() == L'\\' || prefix.back() == L'/')) prefix.pop_back();
    prefix += L'\\';
    auto inside = [&](std::wstring_view path) {
        return path.size() > prefix.size() &&
               CompareStringOrdinal(path.data(), static_cast<int>(prefix.size()), prefix.data(), static_cast<int>(prefix.size()), TRUE) == CSTR_EQUAL;
    };
    // Pairs of strings: the file, then where it goes (empty: deleted). The list ends with an empty name.
    std::wstring kept;
    bool changed = false;
    std::size_t pos = 0;
    while (pos < data.size()) {
        const std::size_t sourceEnd = data.find(L'\0', pos);
        if (sourceEnd == std::wstring::npos || sourceEnd == pos) break;
        const std::wstring source = data.substr(pos, sourceEnd - pos);
        const std::size_t targetEnd = data.find(L'\0', sourceEnd + 1);
        if (targetEnd == std::wstring::npos) break;
        const std::wstring target = data.substr(sourceEnd + 1, targetEnd - sourceEnd - 1);
        pos = targetEnd + 1;
        const std::wstring path = source.starts_with(L"\\??\\") ? source.substr(4) : source;
        if (target.empty() && inside(path) && fs::exists(path, ec)) {
            changed = true;  // a file of ours that is there now: it stays
            continue;
        }
        kept += source;
        kept += L'\0';
        kept += target;
        kept += L'\0';
    }
    if (changed) {
        if (kept.empty()) {
            RegDeleteValueW(key, kValue);
        } else {
            kept += L'\0';
            RegSetValueExW(key, kValue, 0, REG_MULTI_SZ, reinterpret_cast<const BYTE*>(kept.data()), static_cast<DWORD>(kept.size() * sizeof(wchar_t)));
        }
    }
    RegCloseKey(key);
}

void ReleaseFolder(const fs::path& folder) {
    std::error_code ec;
    // Windows compares file names ordinally without case (its own upper-case table), whatever
    // the locale: so do these.
    auto same = [](std::wstring_view a, std::wstring_view b) {
        return CompareStringOrdinal(a.data(), static_cast<int>(a.size()), b.data(), static_cast<int>(b.size()), TRUE) == CSTR_EQUAL;
    };
    const fs::path root = fs::absolute(folder, ec).lexically_normal();
    std::wstring prefix = root.wstring();
    while (!prefix.empty() && (prefix.back() == L'\\' || prefix.back() == L'/')) prefix.pop_back();  // "C:\...\WSA-Next\"
    prefix += L'\\';
    const std::wstring self = prefix + Config::kExeName;
    auto inside = [&](std::wstring_view path) { return path.size() > prefix.size() && same(path.substr(0, prefix.size()), prefix); };

    // The package's programs, libraries and disks: what a process can hold so that it cannot be
    // replaced. Not only WSA's own processes hold them: the Hyper-V worker process of the VM
    // (System32) loads the package's lxutil.dll and wsldevicehost.dll.
    std::vector<std::wstring> files;
    for (fs::recursive_directory_iterator it(root, fs::directory_options::skip_permission_denied, ec), end; !ec && it != end;
         it.increment(ec)) {
        if (!it->is_regular_file(ec)) continue;
        const std::wstring path = it->path().wstring();
        const std::wstring extension = it->path().extension().wstring();
        if ((same(extension, L".dll") || same(extension, L".exe") || same(extension, L".vhdx")) && !same(path, self)) files.push_back(path);
    }
    std::vector<DWORD> ids;
    DWORD session = 0;
    wchar_t key[CCH_RM_SESSION_KEY + 1]{};
    if (!files.empty() && RmStartSession(&session, 0, key) == ERROR_SUCCESS) {
        std::vector<LPCWSTR> names;
        for (const auto& f : files) names.push_back(f.c_str());
        UINT needed = 0, count = 0;
        DWORD reasons = 0;
        if (RmRegisterResources(session, static_cast<UINT>(names.size()), names.data(), 0, nullptr, 0, nullptr) == ERROR_SUCCESS &&
            RmGetList(session, &needed, &count, nullptr, &reasons) == ERROR_MORE_DATA && needed) {
            std::vector<RM_PROCESS_INFO> info(needed);
            count = needed;
            if (RmGetList(session, &needed, &count, info.data(), &reasons) == ERROR_SUCCESS)
                for (UINT i = 0; i < count; ++i) ids.push_back(info[i].Process.dwProcessId);
        }
        RmEndSession(session);
    }

    // Each holder is awaited; only WSA's own programs (in the folder) are ended when they stay.
    struct Holder {
        KernelHandle process;
        bool ours;
    };
    std::vector<Holder> holders;
    for (const DWORD id : ids) {
        if (id == GetCurrentProcessId() || holders.size() >= MAXIMUM_WAIT_OBJECTS) continue;
        KernelHandle process(OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION | SYNCHRONIZE | PROCESS_TERMINATE, FALSE, id));
        if (!process) process.reset(OpenProcess(SYNCHRONIZE, FALSE, id));  // a system process: awaited only
        if (!process) continue;
        wchar_t image[32768];
        DWORD size = static_cast<DWORD>(std::size(image));
        const bool known = QueryFullProcessImageNameW(process.get(), 0, image, &size) != FALSE;
        const std::wstring path = known ? std::wstring(image, size) : std::wstring();
        if (known && same(fs::path(path).filename().wstring(), Config::kExeName)) continue;  // this program, the host
        holders.push_back({std::move(process), known && inside(path)});
    }
    if (holders.empty()) return;
    std::vector<HANDLE> handles;
    for (const auto& h : holders) handles.push_back(h.process.get());
    const DWORD count = static_cast<DWORD>(handles.size());
    if (WaitForMultipleObjects(count, handles.data(), TRUE, 20000) != WAIT_TIMEOUT) return;
    for (const auto& h : holders)
        if (h.ours && WaitForSingleObject(h.process.get(), 0) == WAIT_TIMEOUT) TerminateProcess(h.process.get(), ERROR_PROCESS_ABORTED);
    WaitForMultipleObjects(count, handles.data(), TRUE, 10000);
}

Guest::VmStop Stop() {
    const auto package = FindWsa();
    if (!package) return Guest::VmStop::NotRunning;
    KernelHandle client;
    return Guest::StopVm(
        [&] {
            Adb::ForgetInAdbServer();  // its reconnection would start Android again at once
            client = StartShutdown(package->location);
        },
        30000);
}

void DefaultWsaSettings() {
    // WSA Settings' own names, in the package's LocalSettings (Settings\settings.dat).
    constexpr const wchar_t* kOffByDefault[] = {L"DeveloperModeEnabled", L"OptionalDiagnosticDataEnabled"};
    try {
        const auto data = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily);
        auto values = data.LocalSettings().Values();
        for (const wchar_t* name : kOffByDefault)
            if (!values.HasKey(name)) values.Insert(name, winrt::box_value(false));
    } catch (const winrt::hresult_error&) {
        // no data store yet: WSA keeps its own defaults
    }
}

namespace {
constexpr wchar_t kUserFolderSharing[] = L"UserFolderSharingEnabled";  // WSA Settings' own names
constexpr wchar_t kCustomSharedFolder[] = L"CustomSharedUserFolderPath";
}

fs::path SharedUserFolder() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        if (values.HasKey(kCustomSharedFolder)) {
            const winrt::hstring custom = winrt::unbox_value_or<winrt::hstring>(values.Lookup(kCustomSharedFolder), {});
            if (!custom.empty()) return fs::path(std::wstring(custom));
        }
    } catch (const winrt::hresult_error&) {
        // no data store yet: the default below
    }
    PWSTR profile = nullptr;
    fs::path folder;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Profile, 0, nullptr, &profile))) folder = profile;
    CoTaskMemFree(profile);
    return folder;
}

bool UserFolderSharing() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        return values.HasKey(kUserFolderSharing) && winrt::unbox_value_or<bool>(values.Lookup(kUserFolderSharing), false);
    } catch (const winrt::hresult_error&) {
        return false;  // WSA not installed for this user: its default
    }
}

Result<> SetUserFolderSharing(bool enabled) {
    try {
        auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                          .LocalSettings()
                          .Values();
        values.Insert(kUserFolderSharing, winrt::box_value(enabled));
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_CTX_FOLDER_SHARING), static_cast<unsigned long>(e.code())));
    }
}

bool DeveloperMode() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        return values.HasKey(L"DeveloperModeEnabled") && winrt::unbox_value_or<bool>(values.Lookup(L"DeveloperModeEnabled"), false);
    } catch (const winrt::hresult_error&) {
        return false;
    }
}

Result<> SetDeveloperMode(bool enabled) {
    try {
        auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                          .LocalSettings()
                          .Values();
        values.Insert(L"DeveloperModeEnabled", winrt::box_value(enabled));
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_MI_DEV_MODE), static_cast<unsigned long>(e.code())));
    }
}

Result<> OpenWsaDeveloperSettings() { return OpenUri(L"wsa-settings:developers"); }

std::uint64_t VmMemory() {
    try {
        const auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                                .LocalSettings()
                                .Values();
        return values.HasKey(L"VMMemoryAllocation") ? winrt::unbox_value_or<std::uint64_t>(values.Lookup(L"VMMemoryAllocation"), 0) : 0;
    } catch (const winrt::hresult_error&) {
        return 0;
    }
}

Result<> SetVmMemory(std::uint64_t bytes) {
    try {
        auto values = winrt::Windows::Management::Core::ApplicationDataManager::CreateForPackageFamily(Config::kPackageFamily)
                          .LocalSettings()
                          .Values();
        if (bytes == 0) values.Remove(L"VMMemoryAllocation");  // WSA's default
        else values.Insert(L"VMMemoryAllocation", winrt::box_value(bytes));
        return {};
    } catch (const winrt::hresult_error& e) {
        return Fail(ErrorText(Text::Get(IDS_MI_MEMORY), static_cast<unsigned long>(e.code())));
    }
}

namespace {
constexpr wchar_t kWsaClientKey[] = L"Software\\Microsoft\\WSA";  // WsaClient's own settings (HKCU)
constexpr wchar_t kVulkanDriver[] = L"VulkanDriver";
constexpr DWORD kVulkanDriverD3D12 = 2;
constexpr wchar_t kGraphicsBackend[] = L"GraphicsBackend";  // read by WSA-Next's libGLESv2.dll
}  // namespace

bool Gles31() { return _wcsicmp(Settings::Read(kGraphicsBackend).c_str(), L"vulkan") == 0; }

Result<> SetGles31(bool enabled) {
    const std::wstring backend = enabled ? L"vulkan" : L"d3d11";
    const LSTATUS status = RegSetKeyValueW(HKEY_CURRENT_USER, Config::kRegKey, kGraphicsBackend, REG_SZ,
                                           backend.c_str(), static_cast<DWORD>((backend.size() + 1) * sizeof(wchar_t)));
    if (status != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_MI_GLES31), static_cast<unsigned long>(status)));
    return {};
}

bool VulkanForApps() {
    DWORD driver = 0;
    DWORD size = sizeof driver;
    return RegGetValueW(HKEY_CURRENT_USER, kWsaClientKey, kVulkanDriver, RRF_RT_REG_DWORD, nullptr, &driver, &size) == ERROR_SUCCESS &&
           driver == kVulkanDriverD3D12;
}

Result<> SetVulkanForApps(bool enabled) {
    LSTATUS status = ERROR_SUCCESS;
    if (enabled) {
        const DWORD d3d12 = kVulkanDriverD3D12;
        status = RegSetKeyValueW(HKEY_CURRENT_USER, kWsaClientKey, kVulkanDriver, REG_DWORD, &d3d12, sizeof d3d12);
    } else {
        status = RegDeleteKeyValueW(HKEY_CURRENT_USER, kWsaClientKey, kVulkanDriver);
        if (status == ERROR_FILE_NOT_FOUND) status = ERROR_SUCCESS;  // already WSA's default
    }
    if (status != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_MI_VULKAN_APPS), static_cast<unsigned long>(status)));
    return {};
}

bool SmartAppControlOn() {
    // 0 off, 1 on, 2 evaluation (Windows only watches then); written by Windows Security.
    DWORD state = 0, size = sizeof state;
    return RegGetValueW(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\CI\\Policy", L"VerifiedAndReputablePolicyState",
                        RRF_RT_REG_DWORD, nullptr, &state, &size) == ERROR_SUCCESS &&
           state == 1;
}

bool VirtualizationOffInFirmware() {
#if defined(_M_X64)
    // With Hyper-V running (Virtual Machine Platform on), Windows itself is Hyper-V's root
    // partition and the processor feature reads false, so the root partition's own right to
    // create partitions counts as virtualization on.
    int r[4]{};
    __cpuid(r, 1);
    if (static_cast<unsigned>(r[2]) & 0x80000000u) {  // Windows runs on a hypervisor
        __cpuid(r, 0x40000000);
        const bool hyperV = r[1] == 0x7263694D && r[2] == 0x666F736F && r[3] == 0x76482074;  // "Microsoft Hv"
        if (hyperV && static_cast<unsigned>(r[0]) >= 0x40000003u) {
            __cpuid(r, 0x40000003);
            if (r[1] & 1) return false;  // CreatePartitions: the root partition
        }
    }
    return !IsProcessorFeaturePresent(PF_VIRT_FIRMWARE_ENABLED);
#else
    return false;
#endif
}

namespace {

// An Android app through WsaClient's execution alias ("/launch wsa://<package>"), started in the
// package folder; the shell's URI handler is the fallback. A code integrity policy that refuses
// WsaClient.exe (Smart App Control: unsigned files without a reputation) is said as such: the
// URI handler would only add "no application is associated" (1155) on top (#30).
Result<> LaunchAndroidApp(const fs::path& folder, const std::wstring& package) {
    if (VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));  // WsaClient would only spin
    const std::wstring uri = L"wsa://" + package;
    if (const fs::path client = WsaClientAlias(); !client.empty()) {
        std::wstring command = std::format(L"\"{}\" /launch {}", client.wstring(), uri);
        STARTUPINFOW si{sizeof si};
        PROCESS_INFORMATION pi{};
        std::error_code ec;
        const wchar_t* directory = !folder.empty() && fs::is_directory(folder, ec) ? folder.c_str() : nullptr;
        if (CreateProcessW(client.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, directory, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            return {};
        }
        if (GetLastError() == ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION) return Fail(Text::Get(IDS_SAC_BLOCKED));
    }
    auto opened = OpenUri(uri);
    if (!opened && SmartAppControlOn()) return Fail(Text::Get(IDS_SAC_BLOCKED));
    return opened;
}

}  // namespace

Result<> LaunchAndroid() {
    // The installed release names its variant ("variant": "Google Play") in release.json.
    bool googlePlay = false;
    fs::path folder;
    if (const auto package = FindWsa()) {
        folder = package->location;
        std::ifstream file(folder / L"release.json", std::ios::binary);
        const std::string raw((std::istreambuf_iterator<char>(file)), std::istreambuf_iterator<char>());
        std::smatch variant;
        static const std::regex kVariant(R"re("variant"\s*:\s*"([^"]*)")re");
        googlePlay = std::regex_search(raw, variant, kVariant) && variant[1].str().find("Google") != std::string::npos;
    }
    return LaunchAndroidApp(folder, googlePlay ? L"com.android.vending" : L"com.android.settings");
}

Result<> LaunchApp(const std::wstring& package) {
    fs::path folder;
    if (const auto wsa = FindWsa()) folder = wsa->location;
    return LaunchAndroidApp(folder, package);
}

Result<> StartAndroid() {
    if (VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));
    const fs::path client = WsaClientAlias();
    if (client.empty()) return Fail(Text::Get(IDS_APK_NO_WSA));
    std::wstring command = std::format(L"\"{}\" /launch wsa://system", client.wstring());
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(client.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        const DWORD error = GetLastError();
        if (error == ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION) return Fail(Text::Get(IDS_SAC_BLOCKED));
        return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, L"wsa://system"), error));
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return {};
}

Result<> ShareWithAndroidApp(const std::wstring& package, const std::vector<fs::path>& files) {
    // A package name only (letters, digits, '_' and single dots): it goes on WsaClient's command line.
    const bool valid = !package.empty() && package.size() <= 255 && package.front() != L'.' && package.back() != L'.' &&
                       package.find(L"..") == std::wstring::npos && std::ranges::all_of(package, [](wchar_t c) {
                           return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'.';
                       });
    if (!valid || files.empty()) return Fail(Text::Get(IDS_UNKNOWN_ERROR));
    if (VirtualizationOffInFirmware()) return Fail(Text::Get(IDS_VIRT_OFF));
    const fs::path client = WsaClientAlias();
    if (client.empty()) return Fail(Text::Get(IDS_APK_NO_WSA));
    // WsaClient /share <package> <file>...: Android gets content://com.microsoft.windows.content.provider
    // URIs with read access in ACTION_SEND (ACTION_SEND_MULTIPLE for several), WSA's own file sharing;
    // WsaClient asks the app which file types it takes and tells the user about the ones it does not.
    std::wstring command = std::format(L"\"{}\" /share {}", client.wstring(), package);
    for (const fs::path& file : files) {
        std::error_code ec;
        const fs::path full = fs::absolute(file, ec);
        if (ec || !fs::is_regular_file(full, ec)) return Fail(ErrorText(file.wstring(), ERROR_FILE_NOT_FOUND));
        command += std::format(L" \"{}\"", full.wstring());  // file names hold no quotes
    }
    if (command.size() >= 32767) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, L"/share"), ERROR_FILENAME_EXCED_RANGE));
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(client.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        const DWORD error = GetLastError();
        if (error == ERROR_SYSTEM_INTEGRITY_POLICY_VIOLATION) return Fail(Text::Get(IDS_SAC_BLOCKED));
        return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, L"/share"), error));
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return {};
}

Result<> LaunchAndroidSettings() {
    fs::path folder;
    if (const auto package = FindWsa()) folder = package->location;
    return LaunchAndroidApp(folder, L"com.android.settings");
}

Result<> OpenUri(const std::wstring& uri) {
    SHELLEXECUTEINFOW info{sizeof info};
    info.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
    info.lpVerb = L"open";
    info.lpFile = uri.c_str();
    info.nShow = SW_SHOWNORMAL;
    if (!ShellExecuteExW(&info)) return Fail(ErrorText(Text::Format(IDS_CTX_OPEN, uri), GetLastError()));
    return {};
}

}  // namespace WN::Install
