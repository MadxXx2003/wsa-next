// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "core/System.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/Text.h"
#include "support/Wmi.h"
#include <Windows.h>
#include <format>

namespace WN::Core {
namespace {

constexpr wchar_t kCurrentVersion[] = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
constexpr wchar_t kAppModelUnlock[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AppModelUnlock";
constexpr wchar_t kOptionalFeatures[] = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Component Based Servicing\\Notifications\\OptionalFeatures";

std::wstring RegString(const wchar_t* key, const wchar_t* name) {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes < 2) return {};
    std::wstring value(bytes / sizeof(wchar_t), L'\0');
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_SZ, nullptr, value.data(), &bytes) != ERROR_SUCCESS) return {};
    value.resize(wcsnlen(value.c_str(), value.size()));
    return value;
}

DWORD RegDword(const wchar_t* key, const wchar_t* name, DWORD fallback) {
    DWORD value = 0, bytes = sizeof value;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key, name, RRF_RT_REG_DWORD, nullptr, &value, &bytes) != ERROR_SUCCESS) return fallback;
    return value;
}

// RtlGetVersion is not subject to the manifest-based version lie of GetVersionEx.
RTL_OSVERSIONINFOW RealVersion() {
    RTL_OSVERSIONINFOW info{sizeof info};
    using Fn = LONG(WINAPI*)(RTL_OSVERSIONINFOW*);
    if (const HMODULE ntdll = GetModuleHandleW(L"ntdll.dll"))
        if (const auto fn = reinterpret_cast<Fn>(GetProcAddress(ntdll, "RtlGetVersion"))) fn(&info);
    return info;
}

// An optional feature's state. Component servicing records it as "Selection" (1 enabled, 0 disabled,
// set at once by DISM, before the restart) under Notifications\OptionalFeatures\<name>, and that
// matches Win32_OptionalFeature wherever the key exists. The WMI query enumerates every optional
// feature through servicing: a second or two, minutes on some Insider builds, and nothing cancels it
// (discussion #24, the window stalled on "Checking Windows"). WMI stays for a feature without the key.
std::optional<bool> FeatureEnabled(const wchar_t* name) {
    const std::wstring key = std::format(L"{}\\{}", kOptionalFeatures, name);
    DWORD selection = 0, bytes = sizeof selection;
    if (RegGetValueW(HKEY_LOCAL_MACHINE, key.c_str(), L"Selection", RRF_RT_REG_DWORD, nullptr, &selection, &bytes) == ERROR_SUCCESS &&
        selection <= 1)
        return selection == 1;
    const Wmi::ComScope com;
    auto svc = Wmi::Service::Connect(L"ROOT\\CIMV2");
    if (!svc) return std::nullopt;
    auto rows = svc->Query(std::format(L"SELECT InstallState FROM Win32_OptionalFeature WHERE Name = '{}'", Wmi::Quote(name)));
    if (!rows || rows->empty()) return std::nullopt;
    const auto state = Wmi::GetU32((*rows)[0].get(), L"InstallState");
    if (!state) return std::nullopt;
    return *state == 1;  // 1 enabled, 2 disabled, 3 absent
}

}  // namespace

bool SystemInfo::Supported() const { return build >= Config::kMinWindowsBuild; }
bool SystemInfo::NeedsPatch() const { return build >= Config::kPatchFromBuild && !clientPatched; }

bool WsaClientPatched(const std::filesystem::path& folder) {
    // WSAPatch: 0xC943 75 -> EB (jne -> jmp), 0x81EE7 78 26 -> 90 90 (js -> nop nop). Any other
    // client (another WSA version, the clean one) counts as not patched.
    struct Byte {
        LONG offset;
        BYTE value;
    };
    constexpr Byte kPatch[] = {{0xC943, 0xEB}, {0x81EE7, 0x90}, {0x81EE8, 0x90}};
    const FileHandle file(CreateFileW((folder / L"WsaClient" / L"WsaClient.exe").c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                                  nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!file) return false;
    for (const Byte& b : kPatch) {
        BYTE value = 0;
        DWORD read = 0;
        if (SetFilePointer(file.get(), b.offset, nullptr, FILE_BEGIN) == INVALID_SET_FILE_POINTER ||
            !ReadFile(file.get(), &value, 1, &read, nullptr) || read != 1 || value != b.value)
            return false;
    }
    return true;
}

std::wstring SystemInfo::Version() const {
    std::wstring name = edition.empty() ? std::wstring(L"Windows") : edition;
    // The registry still says "Windows 10" in ProductName on Windows 11.
    if (build >= 22000 && name.starts_with(L"Windows 10")) name.replace(8, 2, L"11");
    if (!displayVersion.empty()) name += L" " + displayVersion;
    return std::format(L"{} ({}.{})", name, build, revision);
}

SystemInfo Inspect() {
    SystemInfo info;
    const RTL_OSVERSIONINFOW v = RealVersion();
    info.build = v.dwBuildNumber;
    info.revision = RegDword(kCurrentVersion, L"UBR", 0);
    info.edition = RegString(kCurrentVersion, L"ProductName");
    info.displayVersion = RegString(kCurrentVersion, L"DisplayVersion");
    info.virtualMachinePlatform = FeatureEnabled(L"VirtualMachinePlatform");
    info.virtualizationOff = Install::VirtualizationOffInFirmware();
    info.developerMode = RegDword(kAppModelUnlock, L"AllowDevelopmentWithoutDevLicense", 0) != 0;
    info.package = Install::FindWsa();
    if (!info.package) info.otherUser = Install::FindWsaOfOtherUser();
    if (info.build >= Config::kPatchFromBuild && info.package && !info.package->location.empty())
        info.clientPatched = WsaClientPatched(info.package->location);
    return info;
}

Result<> EnableDeveloperMode() {
    const DWORD one = 1;
    const LSTATUS s = RegSetKeyValueW(HKEY_LOCAL_MACHINE, kAppModelUnlock, L"AllowDevelopmentWithoutDevLicense", REG_DWORD, &one, sizeof one);
    if (s != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_CTX_DEVMODE), static_cast<unsigned long>(s)));
    return {};
}

Result<> DisableDeveloperMode() {
    const DWORD zero = 0;
    const LSTATUS s = RegSetKeyValueW(HKEY_LOCAL_MACHINE, kAppModelUnlock, L"AllowDevelopmentWithoutDevLicense", REG_DWORD, &zero, sizeof zero);
    if (s != ERROR_SUCCESS) return Fail(ErrorText(Text::Get(IDS_CTX_DEVMODE), static_cast<unsigned long>(s)));
    return {};
}

namespace {

// "dism.exe /online /<verb>-feature /featurename:VirtualMachinePlatform"; true = Windows must restart.
Result<bool> VirtualMachinePlatform(bool enable, const LogFn& log) {
    wchar_t system[MAX_PATH]{};
    GetSystemDirectoryW(system, MAX_PATH);
    const std::wstring dism = std::format(L"{}\\dism.exe", system);
    std::wstring command = std::format(L"\"{}\" /online /{}-feature /featurename:VirtualMachinePlatform{} /norestart /quiet", dism,
                                       enable ? L"enable" : L"disable", enable ? L" /all" : L"");
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    log(Text::Get(enable ? IDS_LOG_ENABLE_VMP : IDS_LOG_DISABLE_VMP));
    if (!CreateProcessW(dism.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi))
        return Fail(ErrorText(Text::Get(IDS_CTX_VMP), GetLastError()));
    const KernelHandle process(pi.hProcess), thread(pi.hThread);
    WaitForSingleObject(process.get(), INFINITE);
    DWORD code = 0;
    GetExitCodeProcess(process.get(), &code);
    if (code == ERROR_SUCCESS_REBOOT_REQUIRED) return true;
    if (code != 0) return Fail(ErrorText(Text::Get(IDS_CTX_VMP), code));
    return false;
}

}  // namespace

Result<bool> EnableVirtualMachinePlatform(const LogFn& log) { return VirtualMachinePlatform(true, log); }
Result<bool> DisableVirtualMachinePlatform(const LogFn& log) { return VirtualMachinePlatform(false, log); }

unsigned Wsl2Distributions() {
    HKEY raw = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Lxss", 0, KEY_READ, &raw) != ERROR_SUCCESS) return 0;
    const RegKey key(raw);
    unsigned count = 0;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD length = static_cast<DWORD>(std::size(name));
        const LSTATUS status = RegEnumKeyExW(key.get(), i, name, &length, nullptr, nullptr, nullptr, nullptr);
        if (status == ERROR_NO_MORE_ITEMS) break;
        if (status != ERROR_SUCCESS) continue;
        // WSL 2 runs a distribution in a virtual machine: bit 0x8 of its "Flags" (7 = WSL 1, 15 = WSL 2;
        // "Version" is the distribution's format, 2 for both). Without "Flags" it counts as WSL 2.
        constexpr DWORD kVmMode = 0x8;
        DWORD flags = kVmMode, size = sizeof(flags);
        (void)RegGetValueW(key.get(), name, L"Flags", RRF_RT_REG_DWORD, nullptr, &flags, &size);
        if (flags & kVmMode) ++count;
    }
    return count;
}

}  // namespace WN::Core
