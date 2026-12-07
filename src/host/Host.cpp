// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <shellapi.h>
#include <ShlObj.h>
#include "host/Host.h"
#include "host/AdbRelay.h"
#include "host/Folders.h"
#include "keymap/Session.h"
#include "host/Guest.h"
#include "host/Identity.h"
#include "host/LastWindow.h"
#include "host/Registration.h"
#include "host/Share.h"
#include "host/Tray.h"
#include "host/Updates.h"
#include "apk/AppsInWindows.h"
#include "apk/Transfer.h"
#include "biometrics/ElevationBridge.h"
#include "biometrics/HelloBridge.h"
#include "core/Install.h"
#include "core/Release.h"
#include "install/Package.h"
#include "install/Privacy.h"
#include "install/Traces.h"
#include "bluetooth/Bridge.h"
#include "nfc/Bridge.h"
#include "bluetooth/Log.h"
#include "support/Config.h"
#include "support/Handle.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Signature.h"
#include "support/Text.h"
#include "telephony/ModemBridge.h"
#include "wifi/WifiBridge.h"
#include <objbase.h>
#include <taskschd.h>
#define SECURITY_WIN32
#include <security.h>
#include <wrl/client.h>
#include <algorithm>
#include <cstring>
#include <filesystem>
#include <memory>
#include <format>
#include <stop_token>
#include <string>
#include <thread>
#include <vector>

#pragma comment(lib, "secur32.lib")
#pragma comment(lib, "taskschd.lib")
#pragma comment(lib, "oleaut32.lib")

namespace WN::Host {
using Microsoft::WRL::ComPtr;
namespace {

constexpr wchar_t kMutex[] = L"Local\\WSA-Next.Host";
constexpr wchar_t kStopEvent[] = L"Local\\WSA-Next.Host.Stop";
constexpr wchar_t kReloadEvent[] = L"Local\\WSA-Next.Host.Reload";
constexpr wchar_t kBluetoothSetting[] = L"Bluetooth";
constexpr wchar_t kElevationSetting[] = L"Elevation";
constexpr wchar_t kElevationSuSetting[] = L"ElevationSu";
constexpr wchar_t kMagiskSetting[] = L"ElevationMagisk";
constexpr wchar_t kMagiskOffPendingSetting[] = L"MagiskOffPending";
constexpr wchar_t kMagiskInAndroidSetting[] = L"MagiskInAndroid";  // as Android last confirmed
constexpr std::uint32_t kMagiskUnconfirmed = 2;                     // changed since: Android has not said yet
constexpr wchar_t kTraySetting[] = L"Tray";
constexpr wchar_t kStopWithLastWindowSetting[] = L"StopWithLastWindow";
constexpr wchar_t kKeymapperSetting[] = L"Keymapper";
constexpr wchar_t kAndroidDriveSetting[] = L"AndroidDrive";
constexpr wchar_t kWindowsDrivesSetting[] = L"WindowsDrives";
constexpr wchar_t kWindowsFoldersSetting[] = L"WindowsFolders";
constexpr wchar_t kAppsInWindowsSetting[] = L"AppsInWindows";
constexpr wchar_t kAppsHidden[] = L"|hidden";  // the host's place of hidden apps (never a path: '|')
constexpr wchar_t kHelloRememberSetting[] = L"HelloRemember";
constexpr wchar_t kOldAutostartTask[] = L"WSA-Next Bluetooth";  // before the host process (2026-11-20)

void Signal(const wchar_t* name) {
    const KernelHandle event(OpenEventW(EVENT_MODIFY_STATE, FALSE, name));
    if (event) SetEvent(event.get());
}

// A bridge on its own thread, in the multithreaded apartment its WinRT calls need.
template <class Bridge>
std::jthread StartBridge(Bridge bridge) {
    return std::jthread([bridge](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        bridge(stop);
        if (SUCCEEDED(com)) CoUninitialize();
    });
}

// BSTR owner for the Task Scheduler interfaces.
class Bstr {
public:
    explicit Bstr(const std::wstring& text) : m_value(SysAllocStringLen(text.data(), static_cast<UINT>(text.size()))) {}
    ~Bstr() { SysFreeString(m_value); }
    Bstr(const Bstr&) = delete;
    Bstr& operator=(const Bstr&) = delete;
    operator BSTR() const { return m_value; }

private:
    BSTR m_value;
};

std::wstring XmlEscape(std::wstring_view text) {
    std::wstring out;
    for (wchar_t c : text) {
        switch (c) {
        case L'&': out += L"&amp;"; break;
        case L'<': out += L"&lt;"; break;
        case L'>': out += L"&gt;"; break;
        case L'"': out += L"&quot;"; break;
        default: out += c; break;
        }
    }
    return out;
}

std::wstring CurrentUser() {
    ULONG size = 0;
    GetUserNameExW(NameSamCompatible, nullptr, &size);
    std::wstring name(size, L'\0');
    if (!GetUserNameExW(NameSamCompatible, name.data(), &size)) return {};
    name.resize(size);
    return name;
}

Result<ComPtr<ITaskFolder>> RootFolder() {
    const auto fail = [](HRESULT hr) { return Fail(ErrorText(Text::Get(IDS_CTX_BT_TASK), static_cast<unsigned long>(hr))); };
    ComPtr<ITaskService> service;
    HRESULT hr = CoCreateInstance(CLSID_TaskScheduler, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(service.GetAddressOf()));
    if (FAILED(hr)) return fail(hr);
    VARIANT empty;
    VariantInit(&empty);
    if (FAILED(hr = service->Connect(empty, empty, empty, empty))) return fail(hr);
    ComPtr<ITaskFolder> root;
    if (FAILED(hr = service->GetFolder(Bstr(L"\\"), root.GetAddressOf()))) return fail(hr);
    return root;
}

// WSA-Next Setup registers .apk, .apks and .xapk as registry values, which Explorer does not
// watch, and its own actions run in session 0, out of Explorer's reach. Setup starts this host in
// the user's session right after it: once for every WSA-Next.exe it installs, the host tells
// Explorer, so that the files' icons and "Open with" are current at once.
void NotifyFileTypes(const std::filesystem::path& exe) {
    constexpr wchar_t kNotified[] = L"FileTypesNotified";
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if (!GetFileAttributesExW(exe.c_str(), GetFileExInfoStandard, &data)) return;
    const DWORD stamp = data.ftLastWriteTime.dwLowDateTime ^ data.ftLastWriteTime.dwHighDateTime ^ data.nFileSizeLow;
    if (Settings::ReadDword(kNotified, 0) == stamp) return;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, nullptr, nullptr);
    Settings::WriteDword(kNotified, stamp);
}

}  // namespace

int RunBackground() {
    const KernelHandle mutex(CreateMutexW(nullptr, TRUE, kMutex));
    if (!mutex || GetLastError() == ERROR_ALREADY_EXISTS) return 0;  // another instance serves this session
    const KernelHandle stopEvent(CreateEventW(nullptr, TRUE, FALSE, kStopEvent));
    const KernelHandle reloadEvent(CreateEventW(nullptr, FALSE, FALSE, kReloadEvent));
    if (!stopEvent || !reloadEvent) return 1;
    ResetEvent(stopEvent.get());
    // Run from the installed copy: a deletion at the next start that an older WSA-Next scheduled for
    // these files (removed, then installed again before a restart) must not take them.
    {
        std::error_code ec;
        const std::filesystem::path folder = Core::HostFolder();
        if (std::filesystem::equivalent(ModulePath(), folder / Config::kExeName, ec)) {
            Install::CancelPendingDeletions(folder);
            NotifyFileTypes(folder / Config::kExeName);
            // "Send to > Android app" (#93) once for this user: WSA-Next Setup, which brings app
            // updates, works in session 0 and cannot make it; one the user deleted stays deleted.
            if (Settings::ReadDword(Config::kSendToSetting, 0) == 0) {
                const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                if (Install::CreateSendToShortcut(Text::Get(IDS_SENDTO_ANDROID_APP), folder / Config::kExeName))
                    Settings::WriteDword(Config::kSendToSetting, 1);
                if (SUCCEEDED(com)) CoUninitialize();
            }
        }
    }
    if (!Signature::OfficialFeatures()) {
        Bt::Log("host: this WSA-Next.exe is not an official build (no publisher signature): "
                "Bluetooth and Windows Hello for Android are not available");
        return 3;
    }
    Bt::Log("host: started");

    // The bridges serve an official WSA-Next release only, as published: the WSA package's folder
    // must hold the publisher-signed manifest and every Android disk with the digest listed in it.
    // Digests are remembered per file, so this reads the disks only after they changed.
    using Core::Release::State;
    Core::Release::SetHostVerdict(State::Checking);
    NotifyHostChanged();
    const auto package = Install::FindWsa();
    const State verdict = Core::Release::VerifyInstalled(package ? package->location : std::filesystem::path(),
                                                         [&] { return WaitForSingleObject(stopEvent.get(), 0) == WAIT_OBJECT_0; });
    Core::Release::SetHostVerdict(verdict);
    NotifyHostChanged();
    if (verdict == State::Unknown) return 0;  // stopped while checking
    if (verdict != State::Official) {
        Bt::Log("host: the installed Android is {} - Bluetooth and Windows Hello are not served",
                verdict == State::Modified  ? "an official release changed after installing"
                : verdict == State::Missing ? "missing"
                                            : "not an official WSA-Next release");
#ifndef _DEBUG
        return 4;
#endif
    }

    std::jthread hello = StartBridge([](std::stop_token stop) { (void)Bio::RunBridge(stop); });
    // Google Play registration of a new installation: offered in a Windows notification
    // (host/Registration.h); a click on Android's own notification does not come back to Android.
    // The window and the command line ask for it through kHostRegisterEvent.
    const KernelHandle registerEvent(CreateEventW(nullptr, FALSE, FALSE, kHostRegisterEvent));
    Settings::WriteDword(kGooglePlayIdKnownSetting, 0);  // until Android hands the ID to this host
    std::jthread registration = StartBridge([](std::stop_token stop) { RunRegistration(stop); });
    // This installation's own serial number for Android (host/Identity.h): DPAPI keeps its seed.
    std::jthread identity = StartBridge([](std::stop_token stop) { RunIdentity(stop); });
    // Contact smart cards exposed to Android as a virtual NFC controller over vsock.
    std::jthread nfc = StartBridge([](std::stop_token stop) { Nfc::RunBridge(stop); });
    // The PC's modem as Android's SIM, network and SMS (ends at once on a PC without one).
    std::jthread modem = StartBridge([](std::stop_token stop) { Tel::RunBridge(stop); });
    // The PC's Wi-Fi connection for Android's WifiManager (wifi/WifiBridge.h); read only.
    std::jthread wifi = StartBridge([](std::stop_token stop) { Wifi::RunBridge(stop); });
    // Windows' consent for WSA's microphone and camera: each change is a change notice, on which
    // the icon tells once that Windows blocks a device (install/Privacy.h).
    std::jthread privacy = StartBridge([](std::stop_token stop) { Install::WatchDeviceAccess(stop); });
    // Android apps installed from Windows (a double click on an .apk): this host relays them.
    std::jthread apps = StartBridge([](std::stop_token stop) { Apk::RunRelay(stop); });
    // A newer WSA-Next or Android release: the icon's dot (host/Updates.h).
    std::jthread updates = StartBridge([](std::stop_token stop) { RunUpdateCheck(stop); });
    std::atomic<bool> adbEnded{false};
    bool appsShown = false;  // Android apps were put back in the Start menu since this host started
    std::wstring appsPlace;  // where appsPlacing keeps them: kAppsHidden, a Start menu folder, or empty
    std::jthread bluetooth, elevation, adb, lastWindow, keymapper, appsPlacing, androidDrive, windowsFolders;
    std::unique_ptr<Tray> tray;
    NotifyHostChanged();
    // A bridge that follows its setting: started when turned on, stopped (and joined) when off.
    auto follow = [](std::jthread& bridge, bool wanted, auto run) {
        if (wanted && !bridge.joinable()) {
            bridge = StartBridge(run);
        } else if (!wanted && bridge.joinable()) {
            bridge.request_stop();
            bridge.join();
            bridge = {};
        }
    };
    // The elevation bridge and what it tells Android: "su for root apps", Magisk mode, or - with
    // root off but a Magisk mode Android has not dropped yet - only that Magisk is off.
    auto bridgeMode = [] {
        const bool root = ElevationEnabled();
        return Bio::Elevation::Mode{root && ElevationSuEnabled(), root && MagiskEnabled(), !root && MagiskOffPending()};
    };
    Bio::Elevation::Mode mode = bridgeMode();
    for (;;) {
        follow(bluetooth, BluetoothEnabled(), [](std::stop_token stop) { (void)Bt::RunBridge(stop); });
        follow(lastWindow, StopWithLastWindowEnabled(), [](std::stop_token stop) { RunLastWindowWatch(stop); });
        follow(keymapper, KeymapperEnabled(), [](std::stop_token stop) { Keymap::RunKeymapper(stop); });
        follow(androidDrive, AndroidDriveEnabled() && AndroidDriveSupported(), [](std::stop_token stop) { RunAndroidDrive(stop); });
        follow(windowsFolders, WindowsDrivesEnabled() || !WindowsFolders().empty(), [](std::stop_token stop) { RunWindowsFolders(stop); });
        WindowsFoldersChanged();  // a running bridge sends Android a changed list
        // Android apps kept out of the Start menu and Settings while the setting is off, or kept in
        // their own Start menu folder (#53); back at once when neither is wanted any more (and at
        // the start, for what an earlier host left hidden).
        {
            const bool hide = !AppsInWindowsEnabled();
            const std::wstring place = hide ? std::wstring(kAppsHidden) : Install::AppsStartMenuFolder().wstring();
            if (appsPlacing.joinable() && place != appsPlace) {
                appsPlacing.request_stop();
                appsPlacing.join();
                appsPlacing = {};
            }
            if (!place.empty() && !appsPlacing.joinable()) {
                appsPlacing = StartBridge([hide](std::stop_token stop) { Apk::RunAppsPlacing(stop, hide); });
            } else if (place.empty() && (place != appsPlace || !appsShown)) {
                if (const unsigned n = Apk::PlaceAndroidApps(false)) Bt::Log("apps in Windows: {} shortcuts, entries or registrations shown again", n);
                appsShown = true;
            }
            appsPlace = place;
        }
        // adb on 127.0.0.1:58526 while WSA's developer mode is on. The relay ends at once while WSA's
        // own WsaClient holds the port (it serves adb itself then), and at the next adb client once
        // WSA Settings turned the mode off: each reload tries again.
        if (adbEnded.exchange(false) && adb.joinable()) {
            adb.join();
            adb = {};
        }
        follow(adb, Install::DeveloperMode(), [&adbEnded](std::stop_token stop) {
            Adb::RunRelay(stop);
            adbEnded = true;
        });
        if (const Bio::Elevation::Mode now = bridgeMode(); now != mode) {
            mode = now;
            if (elevation.joinable()) {  // reconnects below with the new settings
                elevation.request_stop();
                elevation.join();
                elevation = {};
            }
        }
        follow(elevation, ElevationEnabled() || mode.cleanupOnly, [mode](std::stop_token stop) { Bio::Elevation::RunBridge(stop, mode); });
        if (TrayEnabled() && !tray) tray = std::make_unique<Tray>(stopEvent.get());
        else if (!TrayEnabled()) tray.reset();
        NotifyHostChanged();
        const HANDLE events[] = {stopEvent.get(), reloadEvent.get(), registerEvent.get()};
        const DWORD count = registerEvent ? 3 : 2;
        DWORD wait = WaitForMultipleObjects(count, events, FALSE, INFINITE);
        while (wait == WAIT_OBJECT_0 + 2) {
            // The browser is opened through Explorer's COM objects: this thread needs COM.
            const HRESULT com = CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
            RequestRegistration();
            if (SUCCEEDED(com)) CoUninitialize();
            wait = WaitForMultipleObjects(count, events, FALSE, INFINITE);
        }
        if (wait != WAIT_OBJECT_0 + 1) break;
    }
    Bt::Log("host: stopping");
    tray.reset();
    keymapper = {};
    windowsFolders = {};
    lastWindow = {};
    updates = {};
    elevation = {};  // stops and joins the bridges
    bluetooth = {};
    modem = {};
    nfc = {};
    apps = {};
    registration = {};
    hello = {};
    NotifyHostChanged();
    return 0;
}

bool Running() {
    const KernelHandle mutex(OpenMutexW(SYNCHRONIZE, FALSE, kMutex));
    return static_cast<bool>(mutex);
}

std::wstring Executable() {
    const std::filesystem::path installed = Core::HostFolder() / Config::kExeName;
    std::error_code ec;
    return std::filesystem::exists(installed, ec) ? installed.wstring() : ModulePath();
}

Result<> Start() {
    if (Running()) return {};
    const std::wstring exe = Executable();
    std::wstring command = std::format(L"\"{}\" host --background", exe);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(exe.c_str(), command.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW | DETACHED_PROCESS, nullptr, nullptr, &si, &pi))
        return Fail(ErrorText(Text::Get(IDS_CTX_BT_START), GetLastError()));
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    return {};
}

void Stop() {
    // Waiting for the host's mutex returns when the host has ended (it is then abandoned); release
    // and close it at once so that a new host can create it.
    const KernelHandle mutex(OpenMutexW(SYNCHRONIZE, FALSE, kMutex));
    if (!mutex) return;
    Signal(kStopEvent);
    const DWORD wait = WaitForSingleObject(mutex.get(), 10000);
    if (wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED) ReleaseMutex(mutex.get());
}

Result<> Restart() {
    Stop();
    return Start();
}

void Reload() {
    if (Running()) Signal(kReloadEvent);
}

bool BluetoothEnabled() { return Settings::ReadDword(kBluetoothSetting, 0) != 0; }

Result<> SetBluetoothEnabled(bool enabled) {
    Settings::WriteDword(kBluetoothSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

Result<bool> SetDeveloperMode(bool enabled) {
    if (auto r = Install::SetDeveloperMode(enabled); !r) return std::unexpected(r.error());
    const bool live = Apk::ApplyDeveloperMode(enabled);
    if (Running()) Signal(kReloadEvent);  // the adb relay follows the setting
    else if (enabled) (void)Start();
    return live;
}

bool ElevationEnabled() { return Settings::ReadDword(kElevationSetting, 0) != 0; }

Result<> SetElevationEnabled(bool enabled) {
    // Root off also turns Magisk mode off in Android: the bridge stays until Android confirms.
    if (!enabled && MagiskEnabled()) Settings::WriteDword(kMagiskOffPendingSetting, 1);
    if (MagiskEnabled()) Settings::WriteDword(kMagiskInAndroidSetting, kMagiskUnconfirmed);
    Settings::WriteDword(kElevationSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

bool ElevationSuEnabled() { return Settings::ReadDword(kElevationSuSetting, 0) != 0; }

Result<> SetElevationSuEnabled(bool enabled) {
    Settings::WriteDword(kElevationSuSetting, enabled ? 1 : 0);
    if (Running()) Signal(kReloadEvent);
    return {};
}

bool MagiskEnabled() { return Settings::ReadDword(kMagiskSetting, 0) != 0; }

Result<> SetMagiskEnabled(bool enabled) {
    if (!enabled && MagiskEnabled()) Settings::WriteDword(kMagiskOffPendingSetting, 1);
    if (enabled) Settings::WriteDword(kMagiskOffPendingSetting, 0);
    Settings::WriteDword(kMagiskInAndroidSetting, kMagiskUnconfirmed);
    Settings::WriteDword(kMagiskSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return Start();
}

bool MagiskOffPending() { return Settings::ReadDword(kMagiskOffPendingSetting, 0) != 0; }

void ConfirmMagisk(bool onInAndroid) {
    Settings::WriteDword(kMagiskInAndroidSetting, onInAndroid ? 1 : 0);
    if (!onInAndroid && MagiskOffPending()) {
        Settings::WriteDword(kMagiskOffPendingSetting, 0);
        Signal(kReloadEvent);  // a bridge that ran only to say so stops
    }
    NotifyHostChanged();  // the window restarts Android once Android has what it needs
}

std::optional<bool> MagiskInAndroid() {
    const std::uint32_t state = Settings::ReadDword(kMagiskInAndroidSetting, 0);
    if (state == kMagiskUnconfirmed) return std::nullopt;
    return state != 0;
}

std::uint32_t HelloRememberMinutes() { return Settings::ReadDword(kHelloRememberSetting, 0); }

void SetHelloRememberMinutes(std::uint32_t minutes) { Settings::WriteDword(kHelloRememberSetting, minutes); }

bool StopWithLastWindowEnabled() { return Settings::ReadDword(kStopWithLastWindowSetting, 0) != 0; }

Result<> SetStopWithLastWindow(bool enabled) {
    Settings::WriteDword(kStopWithLastWindowSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool AndroidDriveEnabled() { return Settings::ReadDword(kAndroidDriveSetting, 0) != 0; }

Result<> SetAndroidDrive(bool enabled) {
    Settings::WriteDword(kAndroidDriveSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool WindowsDrivesEnabled() { return Settings::ReadDword(kWindowsDrivesSetting, 0) != 0; }

namespace {

// The host follows the shares: told when it runs, started when something is shared now.
Result<> ApplyWindowsShares() {
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return WindowsDrivesEnabled() || !WindowsFolders().empty() ? Start() : Result<>{};
}

}  // namespace

Result<> SetWindowsDrives(bool enabled) {
    Settings::WriteDword(kWindowsDrivesSetting, enabled ? 1 : 0);
    return ApplyWindowsShares();
}

std::vector<std::wstring> WindowsFolders() { return Settings::ReadList(kWindowsFoldersSetting); }

Result<> AddWindowsFolder(const std::wstring& path) {
    std::error_code ec;
    std::filesystem::path folder = std::filesystem::absolute(path, ec).lexically_normal();
    if (ec || !std::filesystem::is_directory(folder, ec)) return Fail(Text::Format(IDS_ERR_WINDOWS_FOLDER, path));
    std::wstring text = folder.wstring();
    if (text.size() > 3 && (text.back() == L'\\' || text.back() == L'/')) text.pop_back();  // "C:\Data\" -> "C:\Data"; "C:\" stays
    std::vector<std::wstring> folders = WindowsFolders();
    if (std::ranges::none_of(folders, [&](const std::wstring& f) { return _wcsicmp(f.c_str(), text.c_str()) == 0; })) {
        folders.push_back(text);
        Settings::WriteList(kWindowsFoldersSetting, folders);
    }
    return ApplyWindowsShares();
}

Result<> RemoveWindowsFolder(const std::wstring& path) {
    std::error_code ec;
    std::wstring normalized = std::filesystem::absolute(path, ec).lexically_normal().wstring();
    if (ec) normalized = path;
    while (normalized.size() > 3 && (normalized.back() == L'\\' || normalized.back() == L'/')) normalized.pop_back();
    std::vector<std::wstring> folders = WindowsFolders();
    std::erase_if(folders, [&](const std::wstring& f) {
        return _wcsicmp(f.c_str(), path.c_str()) == 0 || _wcsicmp(f.c_str(), normalized.c_str()) == 0;
    });
    Settings::WriteList(kWindowsFoldersSetting, folders);
    return ApplyWindowsShares();
}

bool KeymapperEnabled() { return Settings::ReadDword(kKeymapperSetting, 1) != 0; }

Result<> SetKeymapper(bool enabled) {
    Settings::WriteDword(kKeymapperSetting, enabled ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    return enabled ? Start() : Result<>{};
}

bool AppsInWindowsEnabled() { return Settings::ReadDword(kAppsInWindowsSetting, 1) != 0; }

Result<> SetAppsInWindows(bool shown) {
    Settings::WriteDword(kAppsInWindowsSetting, shown ? 1 : 0);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    if (!shown || !Install::AppsStartMenuFolder().empty()) return Start();  // the host keeps them out, or in their folder
    Apk::PlaceAndroidApps(false);                                           // nothing has to run for that
    return {};
}

std::wstring AppsFolder() {
    const std::wstring name = Settings::Read(Config::kAppsFolderSetting);
    return Install::IsAppsFolderName(name) ? name : std::wstring();
}

Result<> SetAppsFolder(const std::wstring& name) {
    if (!name.empty() && !Install::IsAppsFolderName(name)) return Fail(Text::Get(IDS_APPS_FOLDER_BAD));
    const std::filesystem::path before = Install::AppsStartMenuFolder();
    Settings::Write(Config::kAppsFolderSetting, name);
    // The folder chosen before gives its shortcuts back to the Start menu (the host takes them on to
    // the new folder) and goes once it is empty. Only the letter case changed: the same folder.
    if (const std::filesystem::path now = Install::AppsStartMenuFolder();
        !before.empty() && _wcsicmp(before.c_str(), now.c_str()) != 0)
        Apk::ReleaseAppsFolder(before);
    if (Running()) {
        Signal(kReloadEvent);
        return {};
    }
    if (!name.empty() && AppsInWindowsEnabled()) return Start();  // the host moves them as WsaClient writes them
    return {};
}

bool TrayEnabled() { return Settings::ReadDword(kTraySetting, 1) != 0; }

Result<> SetTrayEnabled(bool enabled) {
    Settings::WriteDword(kTraySetting, enabled ? 1 : 0);
    if (Running()) Signal(kReloadEvent);
    return {};
}

bool AutostartEnabled() {
    auto root = RootFolder();
    if (!root) return false;
    ComPtr<IRegisteredTask> task;
    return SUCCEEDED((*root)->GetTask(Bstr(kAutostartTask), task.GetAddressOf()));
}

Result<> SetAutostart(bool enable) {
    auto root = RootFolder();
    if (!root) return Fail(root.error());
    (void)(*root)->DeleteTask(Bstr(kOldAutostartTask), 0);
    if (!enable) {
        const HRESULT hr = (*root)->DeleteTask(Bstr(kAutostartTask), 0);
        if (FAILED(hr) && hr != HRESULT_FROM_WIN32(ERROR_FILE_NOT_FOUND))
            return Fail(ErrorText(Text::Get(IDS_CTX_BT_TASK), static_cast<unsigned long>(hr)));
        return {};
    }
    const std::wstring user = XmlEscape(CurrentUser());
    const std::wstring xml = std::format(
        LR"(<?xml version="1.0" encoding="UTF-16"?>
<Task version="1.4" xmlns="http://schemas.microsoft.com/windows/2004/02/mit/task">
  <RegistrationInfo><Description>Gives Android in WSA-Next this PC's Bluetooth adapter and Windows Hello.</Description></RegistrationInfo>
  <Triggers><LogonTrigger><Enabled>true</Enabled><UserId>{0}</UserId></LogonTrigger></Triggers>
  <Principals><Principal id="Author"><UserId>{0}</UserId><LogonType>InteractiveToken</LogonType><RunLevel>HighestAvailable</RunLevel></Principal></Principals>
  <Settings>
    <MultipleInstancesPolicy>IgnoreNew</MultipleInstancesPolicy>
    <DisallowStartIfOnBatteries>false</DisallowStartIfOnBatteries>
    <StopIfGoingOnBatteries>false</StopIfGoingOnBatteries>
    <ExecutionTimeLimit>PT0S</ExecutionTimeLimit>
    <AllowStartOnDemand>true</AllowStartOnDemand>
    <Priority>7</Priority>
  </Settings>
  <Actions Context="Author"><Exec><Command>"{1}"</Command><Arguments>host --background</Arguments></Exec></Actions>
</Task>
)",
        user, XmlEscape(Executable()));
    VARIANT empty;
    VariantInit(&empty);
    ComPtr<IRegisteredTask> task;
    const HRESULT hr = (*root)->RegisterTask(Bstr(kAutostartTask), Bstr(xml), TASK_CREATE_OR_UPDATE, empty, empty,
                                             TASK_LOGON_INTERACTIVE_TOKEN, empty, task.GetAddressOf());
    if (FAILED(hr)) return Fail(ErrorText(Text::Get(IDS_CTX_BT_TASK), static_cast<unsigned long>(hr)));
    return {};
}

}  // namespace WN::Host
