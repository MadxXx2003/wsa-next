// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "app/Cli.h"
#include "app/Console.h"
#include "apk/Bundle.h"
#include "core/Backup.h"
#include "apk/Transfer.h"
#include "biometrics/HelloBridge.h"
#include "biometrics/WindowsHello.h"
#include "bluetooth/Bridge.h"
#include "host/Folders.h"
#include "host/Host.h"
#include "support/Signature.h"
#include "host/Guest.h"
#include "host/Identity.h"
#include "host/Share.h"
#include "keymap/GameWindow.h"
#include "keymap/Profile.h"
#include "keymap/Session.h"
#include "keymap/TouchLink.h"
#include "bluetooth/Log.h"
#include "core/Install.h"
#include "core/Magisk.h"
#include "core/Manifest.h"
#include "core/Release.h"
#include "core/System.h"
#include "core/Uninstall.h"
#include "core/Update.h"
#include "install/Package.h"
#include "install/Privacy.h"
#include "install/Setup.h"
#include "install/Traces.h"
#include "support/Config.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include "telephony/AtModem.h"
#include "telephony/Modem.h"
#include "nfc/Pcsc.h"
#include <Windows.h>
#include <dxgi1_6.h>
#include <objbase.h>
#include <wrl/client.h>
#pragma comment(lib, "dxgi.lib")
#include <algorithm>
#include <charconv>
#include <cwchar>
#include <cwctype>
#include <format>
#include <optional>
#include <span>
#include <stop_token>
#include <string>
#include <vector>

namespace WN::Cli {
namespace {
namespace fs = std::filesystem;

std::wstring Lower(std::wstring_view s) {
    std::wstring out(s);
    for (auto& c : out) c = static_cast<wchar_t>(std::towlower(c));
    return out;
}

bool IsHelp(std::wstring_view arg) {
    static constexpr std::wstring_view kHelp[] = {L"help", L"--help", L"-help", L"-h", L"-?", L"/?", L"/h", L"/help"};
    return std::ranges::contains(kHelp, Lower(arg));
}

struct Args {
    std::wstring command;
    std::vector<std::wstring> positional;
    std::wstring source, dir;
    bool yes = false, filesOnly = false, keepDownloads = false, noProgress = false, all = false, listVms = false,
         helloCheck = false, helloTest = false, fromSetup = false, older = false;
};

std::optional<std::wstring> Parse(std::span<wchar_t*> argv, Args& args) {
    for (std::size_t i = 0; i < argv.size(); ++i) {
        const std::wstring word(argv[i]);
        const std::wstring name = Lower(word);
        auto value = [&](std::wstring& out) -> std::optional<std::wstring> {
            if (i + 1 >= argv.size()) return std::format(L"{} needs a value", word);
            out = argv[++i];
            return std::nullopt;
        };
        if (name == L"--source") { if (auto e = value(args.source)) return e; continue; }
        if (name == L"--dir") { if (auto e = value(args.dir)) return e; continue; }
        if (name == L"--yes" || name == L"-y") { args.yes = true; continue; }
        if (name == L"--files-only") { args.filesOnly = true; continue; }
        if (name == L"--keep-downloads") { args.keepDownloads = true; continue; }
        if (name == L"--older") { args.older = true; continue; }
        if (name == L"--no-progress") { args.noProgress = true; continue; }
        if (name == L"--all") { args.all = true; continue; }
        if (name == L"--from-setup") { args.fromSetup = true; continue; }
        if (name == L"--list-vms") { args.listVms = true; continue; }
        if (name == L"--check") { args.helloCheck = true; continue; }
        if (name == L"--test") { args.helloTest = true; continue; }
        if (name == L"--version") { args.command = L"version"; continue; }
        if (name.starts_with(L"-")) return std::format(L"unknown option {}", word);
        if (args.command.empty()) args.command = name;
        else args.positional.push_back(word);
    }
    return std::nullopt;
}

std::wstring YesNo(std::optional<bool> v) { return !v ? L"unknown" : *v ? L"yes" : L"no"; }

fs::path FolderOf(const Args& args) {
    if (!args.dir.empty()) return fs::absolute(args.dir);
    const std::wstring saved = Settings::Read(L"InstallFolder");
    return saved.empty() ? Core::DefaultFolder() : fs::path(saved);
}

std::wstring SourceOf(const Args& args) {
    if (!args.source.empty()) return SourceUrl(args.source);
    const std::wstring saved = Settings::Read(L"Source", L"github");  // the GUI's choice
    return saved == L"custom" ? Settings::Read(L"CustomManifest") : SourceUrl(saved);
}

std::wstring HelloRememberText(std::uint32_t minutes) {
    if (minutes == 0) return L"off (Windows Hello asks every time)";
    if (minutes == Host::kHelloUntilLocked) return L"until Windows is locked";
    return std::format(L"for {} minutes", minutes);
}

// The PC's memory: installed, and what Windows can use (an integrated GPU keeps a part of it).
std::wstring MemoryText() {
    ULONGLONG installedKb = 0;
    MEMORYSTATUSEX status{sizeof status};
    std::wstring text;
    if (GetPhysicallyInstalledSystemMemory(&installedKb)) text = FormatBytes(installedKb * 1024) + L" installed";
    if (GlobalMemoryStatusEx(&status)) text += (text.empty() ? L"" : L", ") + FormatBytes(status.ullTotalPhys) + L" usable";
    return text.empty() ? L"unknown" : text;
}

// The GPU WsaClient renders Android on: WSA picks it with IDXGIFactory6::EnumAdapterByGpuPreference
// from its GraphicsPreference (0 or none high performance, 1 minimum power, 2 a GPU named in WSA
// Settings), and the driver's version, which most graphics reports need.
std::wstring AndroidGpuText() {
    DWORD preference = 0, size = sizeof preference;
    RegGetValueW(HKEY_LOCAL_MACHINE, L"Software\\Microsoft\\WSA", L"GraphicsPreference", RRF_RT_REG_DWORD, nullptr, &preference, &size);
    Microsoft::WRL::ComPtr<IDXGIFactory6> factory;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(factory.GetAddressOf())))) return L"unknown";
    const DXGI_GPU_PREFERENCE order = preference == 1 ? DXGI_GPU_PREFERENCE_MINIMUM_POWER : DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
    Microsoft::WRL::ComPtr<IDXGIAdapter1> adapter;
    for (UINT i = 0; SUCCEEDED(factory->EnumAdapterByGpuPreference(i, order, IID_PPV_ARGS(adapter.ReleaseAndGetAddressOf()))); ++i) {
        DXGI_ADAPTER_DESC1 desc{};
        if (FAILED(adapter->GetDesc1(&desc)) || (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        std::wstring text = desc.Description;
        LARGE_INTEGER umd{};
        if (SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &umd)))
            text += std::format(L", driver {}.{}.{}.{}", HIWORD(umd.HighPart), LOWORD(umd.HighPart), HIWORD(umd.LowPart), LOWORD(umd.LowPart));
        if (preference == 2) text += L" (WSA Settings may name another GPU)";
        return text;
    }
    return L"none (no hardware GPU)";
}

// Windows' consent for WSA's microphone or camera (install/Privacy.h): Android's own permission
// says nothing about it.
std::wstring DeviceAccessText(Install::Device device) {
    const wchar_t* page = device == Install::Device::Microphone ? L"Microphone" : L"Camera";
    switch (Install::DeviceAccess(device)) {
    case Install::Access::Allowed: return L"allowed by Windows";
    case Install::Access::Ask: return L"Windows asks when Android first uses it";
    case Install::Access::BlockedForWsa: return std::format(L"blocked by Windows for WSA (Settings > Privacy & security > {})", page);
    case Install::Access::BlockedForApps: return std::format(L"blocked by Windows for all apps (Settings > Privacy & security > {})", page);
    case Install::Access::BlockedOnPc: return std::format(L"turned off for this PC (Settings > Privacy & security > {})", page);
    case Install::Access::Unknown: break;
    }
    return L"not asked yet";
}

int Status(Console& con, const Args& args) {
    const Core::SystemInfo s = Core::Inspect();
    const Signature::Origin origin = Signature::Check();
    con.Line(std::format(L"WSA-Next version          {} ({})", Config::kAppVersion, Config::kArch));
    con.Line(std::format(L"WSA-Next build            {}", origin == Signature::Origin::Official      ? L"official (publisher signature)"
                                                          : origin == Signature::Origin::Unsigned    ? L"unofficial (not signed)"
                                                          : origin == Signature::Origin::OtherSigner ? L"unofficial (signed by someone else)"
                                                                                                     : L"modified after signing"));
    con.Line(std::format(L"Windows                   {}", s.Version()));
    con.Line(std::format(L"Memory (PC)               {}", MemoryText()));
    con.Line(std::format(L"Supported                 {}", s.Supported() ? L"yes" : L"no (Windows 11 required)"));
    con.Line(std::format(L"Virtual Machine Platform  {}", YesNo(s.virtualMachinePlatform)));
    if (s.virtualizationOff) con.Line(L"Virtualization            OFF in the BIOS/UEFI: turn on Intel VT-x or AMD SVM there, Android cannot start");
    con.Line(std::format(L"Developer mode            {}", s.developerMode ? L"on" : L"off"));
    if (s.NeedsPatch()) con.Line(L"WSAPatch                  needed on this build");
    if (s.package) {
        con.Line(std::format(L"WSA package               {} ({}{})", s.package->version, s.package->location.wstring(),
                             s.package->developmentMode ? L"" : L", Microsoft Store"));
        const std::uint64_t vm = Install::VmMemory();
        con.Line(std::format(L"Memory for Android        {}", vm ? FormatBytes(vm) : std::wstring(L"WSA's default")));
    } else {
        con.Line(L"WSA package               not registered");
    }
    con.Line(std::format(L"GPU for Android           {}", AndroidGpuText()));
    con.Line(std::format(L"Microphone for Android    {}", DeviceAccessText(Install::Device::Microphone)));
    con.Line(std::format(L"Camera for Android        {}", DeviceAccessText(Install::Device::Camera)));
    const fs::path folder = FolderOf(args);
    const Core::InstalledState state = Core::ReadState(folder);
    con.Line(std::format(L"Install folder            {}", folder.wstring()));
    con.Line(std::format(L"Installed release         {}", state.version.empty() ? std::wstring(L"none") : state.version));
    using Core::Release::State;
    const State verdict = Core::Release::HostVerdict();
    con.Line(std::format(L"Release check (host)      {}", verdict == State::Official   ? L"official release, unchanged"
                                                          : verdict == State::Checking ? L"checking the Android disks"
                                                          : verdict == State::Unsigned ? L"not an official release"
                                                          : verdict == State::Modified ? L"official release changed after installing"
                                                          : verdict == State::Missing  ? L"WSA not installed"
                                                                                       : L"not checked yet"));
    const std::string serial = Host::DeviceSerial(false);
    con.Line(std::format(L"Android serial number     {}", serial.empty() ? std::wstring(L"made at the background host's next start")
                                                                           : std::wstring(serial.begin(), serial.end())));
    if (const std::wstring drive = Host::AndroidDriveLetter(); !drive.empty())
        con.Line(std::format(L"Android's storage         {}", drive));
    if (const auto shares = Host::WindowsShares(); !shares.empty()) {
        std::wstring names;
        for (const Host::WindowsShare& share : shares) names += (names.empty() ? L"" : L", ") + share.name;
        con.Line(std::format(L"Windows in Android        /sdcard/PC: {}", names));
    }
    con.Line(std::format(L"Windows Hello             {}", Bio::StatusText(Bio::CheckAvailability())));
    con.Line(std::format(L"Remember Windows Hello    {}", HelloRememberText(Host::HelloRememberMinutes())));
    con.Line(std::format(L"Root for Android apps     {}", Host::ElevationEnabled() ? L"on (confirmed with Windows Hello)" : L"off"));
    con.Line(std::format(L"Stop with last window     {}", Host::StopWithLastWindowEnabled() ? L"on" : L"off (WSA stops on its own after a while)"));
    if (Install::SmartAppControlOn()) con.Line(L"Smart App Control         on: Windows starts only signed or well-known programs");
    con.Line(std::format(L"OpenGL ES                 {}", Install::Gles31() ? L"3.1 (experimental)" : L"3.0"));
    con.Line(std::format(L"Vulkan for apps           {}", Install::VulkanForApps() ? L"on (experimental)" : L"off"));
    return kOk;
}

int Check(Console& con, const Args& args) {
    const std::wstring url = SourceOf(args);
    auto manifest = Core::LoadManifest(url, {});
    if (!manifest) {
        con.Status(Level::Error, manifest.error());
        return kUnavailable;
    }
    const fs::path folder = FolderOf(args);
    const Core::InstalledState state = Core::ReadState(folder);
    const Core::Plan plan = Core::MakePlan(*manifest, state, Core::Inspect(), folder);
    con.Line(std::format(L"{} {}  {}  {}", manifest->name, manifest->version, manifest->android, manifest->variant));
    con.Line(std::format(L"Source  {}", url));
    con.Line(std::format(L"Folder  {}", folder.wstring()));
    con.Line(std::format(L"Release {}", manifest->official      ? L"official (publisher signature)"
                                        : manifest->catalog.empty() ? L"unofficial (not signed)"
                                                                    : L"unofficial (signature not valid for this manifest)"));
    if (const Core::AppRelease* app = Core::Update::NewerApp(*manifest))
        con.Line(std::format(L"Update  WSA-Next {} is available (this is {}); the window installs it: Help > Update WSA-Next", app->version,
                             Config::kAppVersion));
    if (Core::Update::AppTooOld(*manifest))
        con.Line(std::format(L"Needs   WSA-Next {} or newer to install this release", manifest->app->minimum));
    con.Line();
    for (const Core::PlanItem& item : plan.items) {
        const Core::Component& c = *item.component;
        con.Line(std::format(L"  {:<11} {:<22} {:>10} -> {:>10}  {}", c.id, c.target, FormatBytes(c.packedSize), FormatBytes(c.size),
                             item.needed ? L"download" : L"installed"));
    }
    con.Line();
    if (plan.UpToDate()) con.Status(Level::Success, L"up to date");
    else if (plan.older)
        con.Status(Level::Success, std::format(L"{} is installed, newer than this source's {}: nothing to update "
                                               L"(\"install --older\" goes back to it, {} to download)",
                                               state.version, manifest->version, FormatBytes(plan.downloadBytes)));
    else con.Line(std::format(L"To download: {}, unpacked: {}", FormatBytes(plan.downloadBytes), FormatBytes(plan.diskBytes)));
    return kOk;
}

int Install(Console& con, const Args& args) {
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    const std::wstring url = SourceOf(args);
    con.Status(Level::Info, std::format(L"manifest {}", url));
    auto manifest = Core::LoadManifest(url, {});
    if (!manifest) {
        con.Status(Level::Error, manifest.error());
        return kUnavailable;
    }
    con.set_progress_enabled(!args.noProgress);
    Core::Options options;
    options.folder = FolderOf(args);
    options.registerPackage = !args.filesOnly;
    options.keepDownloads = args.keepDownloads;
    options.allowOlder = args.older;

    Core::Callbacks cb;
    cb.progress = [&](const Core::Progress& p) {
        if (p.permille < 0 || !p.total) return;
        std::wstring detail = std::format(L"{} / {}", FormatBytes(p.done), FormatBytes(p.total));
        if (p.speed) detail += std::format(L"  {}/s", FormatBytes(p.speed));
        con.Progress(p.phase, static_cast<double>(p.done) / static_cast<double>(p.total), detail);
    };
    cb.log = [&](Level level, std::wstring text) { con.Status(level, text); };
    cb.confirm = [&](const std::wstring& question) {
        con.Line(question);
        if (args.yes) {
            con.Line(L"  --yes: accepted");
            return true;
        }
        con.Line(L"  not accepted (add --yes to accept)");
        return false;
    };
    auto outcome = Core::Run(*manifest, options, cb, {});
    con.EndProgress();
    if (!outcome) {
        con.Status(Level::Error, outcome.error());
        return outcome.error() == Text::English(IDS_CANCELED) ? kCanceled : kFailed;
    }
    con.Status(Level::Success, std::format(L"{} {} installed in {}", manifest->name, manifest->version, options.folder.wstring()));
    if (outcome->restartNeeded) {
        con.Status(Level::Warning, L"restart Windows to finish enabling Virtual Machine Platform");
        return kRestart;
    }
    return kOk;
}

int Uninstall(Console& con, const Args& args) {
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    const fs::path folder = FolderOf(args);
    const fs::path data = Install::PackageDataFolder();
    if (!args.yes) {
        if (args.all)
            con.Line(std::format(L"uninstall --all removes WSA-Next ({}) and everything WSA left in Windows, including the Android apps, "
                                 L"their data and the Google account sign-in ({} in {}).",
                                 folder.wstring(), FormatBytes(Install::FolderSize(data)), data.wstring()));
        else
            con.Line(std::format(L"uninstall removes WSA-Next ({}); the Android apps and their data stay in {} for the next installation.",
                                 folder.wstring(), data.wstring()));
        con.Line(L"  not done (add --yes to confirm)");
        return kCanceled;
    }
    // Installed with WSA-Next Setup: Windows Installer removes WSA-Next, and calls back here
    // (--from-setup) before it removes its own files.
    if (!args.fromSetup) {
        if (const auto product = Install::SetupProduct()) {
            // A copy outside the folder Setup removes waits for the end, as `uninstall --yes`
            // followed by `install` in a script needs; the installed copy has to end first.
            std::error_code ec;
            const bool wait = !fs::equivalent(fs::path(ModulePath()).parent_path(), Core::HostFolder(), ec);
            if (!wait) con.Status(Level::Info, std::format(L"WSA-Next Setup ({}) removes WSA-Next now", *product));
            if (auto r = Install::RemoveThroughSetup(*product, args.all, wait); !r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            if (wait) con.Status(Level::Success, Text::Get(args.all ? IDS_STATUS_REMOVED_ALL : IDS_STATUS_REMOVED));
            return kOk;
        }
    }
    Core::Callbacks cb;
    cb.progress = [](const Core::Progress&) {};
    cb.log = [&](Level level, std::wstring text) { con.Status(level, text); };
    cb.confirm = [](const std::wstring&) { return true; };
    auto outcome = Core::Uninstall(folder, args.all ? Core::Removal::Everything : Core::Removal::KeepData, cb);
    if (!outcome) {
        con.Status(Level::Error, outcome.error());
        return kFailed;
    }
    if (!outcome->leftovers.empty()) {
        con.Status(Level::Warning, std::format(L"{} item(s) could not be removed (see above)", outcome->leftovers.size()));
        return kFailed;
    }
    con.Status(Level::Success, Text::Get(args.all ? IDS_STATUS_REMOVED_ALL : IDS_STATUS_REMOVED));
    if (outcome->restartNeeded) {
        con.Status(Level::Warning, L"restart Windows to finish disabling Virtual Machine Platform");
        return kRestart;
    }
    return kOk;
}

std::stop_source g_bluetoothStop;

BOOL WINAPI StopBluetooth(DWORD) {
    g_bluetoothStop.request_stop();
    return TRUE;
}

// The Bluetooth bridge in the foreground: the PC's adapter for Android until Ctrl+C.
int Bluetooth(Console& con, const Args& args) {
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    if (args.listVms) {
        con.Line(Guest::ComputeSystemsJson());
        return kOk;
    }
    if (!Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"Bluetooth for Android is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (Host::Running() && Host::BluetoothEnabled()) {
        con.Status(Level::Warning, L"the WSA-Next background host already serves Bluetooth (turn it off in the window's Bluetooth menu first)");
        return kUnavailable;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    SetConsoleCtrlHandler(StopBluetooth, TRUE);
    const Bt::BridgeResult result = Bt::RunBridge(g_bluetoothStop.get_token());
    SetConsoleCtrlHandler(StopBluetooth, FALSE);
    Bt::SetLogSink(nullptr);
    return result == Bt::BridgeResult::Stopped ? kOk : kUnavailable;
}

#ifdef _DEBUG
std::stop_source g_touchStop;

BOOL WINAPI StopTouch(DWORD) {
    g_touchStop.request_stop();
    return TRUE;
}

// Debug builds, the keymapper's parts:
//   touch tap <x> <y>  one tap through the keymapper's touchscreen in Android, x and y from 0 to 1
//                      across Android's display
//   touch watch        the game window in the foreground, as it changes, until Ctrl+C
//   touch play         the keymapper with the key maps in %LOCALAPPDATA%\WSA-Next\keymaps, until Ctrl+C
int TouchTest(Console& con, const Args& args) {
    if (!args.positional.empty() && Lower(args.positional[0]) == L"play") {
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        con.Line(std::format(L"key maps: {}", Keymap::ProfileFolder().wstring()));
        Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
        SetConsoleCtrlHandler(StopTouch, TRUE);
        Keymap::RunKeymapper(g_touchStop.get_token());
        SetConsoleCtrlHandler(StopTouch, FALSE);
        Bt::SetLogSink(nullptr);
        return kOk;
    }
    if (!args.positional.empty() && Lower(args.positional[0]) == L"watch") {
        SetConsoleCtrlHandler(StopTouch, TRUE);
        Keymap::RunGameWindowWatch(g_touchStop.get_token(), [&con](const std::optional<Keymap::GameWindow>& game) {
            if (!game) {
                con.Line(L"no Android app in the foreground");
                return;
            }
            const RECT& c = game->content;
            con.Line(std::format(L"{}  Android {},{} - {},{} ({}x{}), caption {}, dpi {}", game->package, c.left, c.top, c.right, c.bottom,
                                 c.right - c.left, c.bottom - c.top, c.top - game->client.top, game->dpi));
        });
        SetConsoleCtrlHandler(StopTouch, FALSE);
        return kOk;
    }
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    auto fraction = [](const std::wstring& text) -> std::optional<double> {
        wchar_t* end = nullptr;
        const double v = std::wcstod(text.c_str(), &end);
        if (end == text.c_str() || *end || v < 0.0 || v > 1.0) return std::nullopt;
        return v;
    };
    const auto x = args.positional.size() == 3 ? fraction(args.positional[1]) : std::nullopt;
    const auto y = args.positional.size() == 3 ? fraction(args.positional[2]) : std::nullopt;
    if (args.positional.empty() || Lower(args.positional[0]) != L"tap" || !x || !y) {
        con.Err(L"touch tap <x> <y>   (0 to 1 across Android's display)\ntouch watch\ntouch play\n");
        return kUsage;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    int result = kOk;
    {
        Keymap::TouchLink link;
        if (WaitForSingleObject(link.ConnectedEvent(), 60'000) != WAIT_OBJECT_0) {
            con.Status(Level::Error, L"Android's touchscreen did not connect within a minute (is wsa-touch running?)");
            result = kUnavailable;
        } else {
            Keymap::Touch::Contact finger;
            finger.flags = Keymap::Touch::kDown;
            finger.x = static_cast<std::uint16_t>(*x * Keymap::Touch::kMaxCoordinate + 0.5);
            finger.y = static_cast<std::uint16_t>(*y * Keymap::Touch::kMaxCoordinate + 0.5);
            link.Send({&finger, 1});
            finger.flags = 0;
            link.Send({&finger, 1});
            con.Status(Level::Success, std::format(L"tap at {}, {} sent", finger.x, finger.y));
        }
    }
    Bt::SetLogSink(nullptr);
    return result;
}
#endif

std::stop_source g_helloStop;

BOOL WINAPI StopHello(DWORD) {
    g_helloStop.request_stop();
    return TRUE;
}

// hello remember [off|5|30|lock]: how long a Windows Hello verification lets Android apps in.
int HelloRemember(Console& con, const Args& args) {
    if (args.positional.empty()) {
        con.Line(std::format(L"Remember Windows Hello  {}", HelloRememberText(Host::HelloRememberMinutes())));
        return kOk;
    }
    const std::wstring value = Lower(args.positional[0]);
    const std::uint32_t minutes = value == L"off" ? 0u : value == L"5" ? 5u : value == L"30" ? 30u : value == L"lock" ? Host::kHelloUntilLocked : 1u;
    if (minutes == 1u) {
        con.Err(L"hello remember: off, 5, 30 or lock\n");
        return kUsage;
    }
    if (minutes != 0 && !args.yes) {
        con.Line(L"After one Windows Hello confirmation, Android apps that ask for a fingerprint (a bank or a broker,\n"
                 L"for example) get in without asking again; so does anyone using this PC meanwhile. Locking Windows,\n"
                 L"sleep with a sign-in and signing out end it; root for Android apps still asks every time.");
        con.Status(Level::Warning, L"add --yes to accept this at your own responsibility");
        return kCanceled;
    }
    Host::SetHelloRememberMinutes(minutes);
    con.Status(Level::Success, std::format(L"Remember Windows Hello: {}", HelloRememberText(minutes)));
    return kOk;
}

// Windows Hello bridge (or availability/prompt self-test) for Android biometrics.
int Hello(Console& con, const Args& args) {
    if (!args.positional.empty() && Lower(args.positional[0]) == L"remember") {
        Args rest = args;
        rest.positional.erase(rest.positional.begin());
        return HelloRemember(con, rest);
    }
    if (args.helloCheck) {
        const Bio::HelloStatus status = Bio::CheckAvailability();
        con.Line(std::format(L"Windows Hello  {}", Bio::StatusText(status)));
        return status == Bio::HelloStatus::Available ? kOk : kUnavailable;
    }
    if (args.helloTest) {
        const Bio::HelloStatus status = Bio::CheckAvailability();
        con.Line(std::format(L"Windows Hello  {}", Bio::StatusText(status)));
        if (status != Bio::HelloStatus::Available) return kUnavailable;
        con.Line(Bio::VerifiesThroughHelper() ? L"Asked by       a helper with your own token (this prompt is elevated)"
                                              : L"Asked by       this process");
        const Bio::VerifyResult r = Bio::RequestVerification(L"WSA-Next Windows Hello test");
        const wchar_t* text = r == Bio::VerifyResult::Verified ? L"verified"
                              : r == Bio::VerifyResult::Canceled ? L"canceled"
                              : r == Bio::VerifyResult::Busy ? L"busy"
                              : r == Bio::VerifyResult::NotAvailable ? L"not available"
                                                                     : L"failed";
        con.Status(r == Bio::VerifyResult::Verified ? Level::Success : Level::Warning, std::format(L"Result: {}", text));
        return r == Bio::VerifyResult::Verified ? kOk : r == Bio::VerifyResult::Canceled ? kCanceled : kFailed;
    }
    if (!IsElevated()) {
        con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
        return kUnavailable;
    }
    if (!Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"Windows Hello for Android is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (Host::Running()) {
        con.Status(Level::Warning, L"the WSA-Next background host already serves Windows Hello (see the log in %LOCALAPPDATA%\\WSA-Next)");
        return kUnavailable;
    }
    Bt::SetLogSink([&con](std::string_view line) { con.Line(FromUtf8(line)); });
    SetConsoleCtrlHandler(StopHello, TRUE);
    const Bio::BridgeResult result = Bio::RunBridge(g_helloStop.get_token());
    SetConsoleCtrlHandler(StopHello, FALSE);
    Bt::SetLogSink(nullptr);
    return result == Bio::BridgeResult::Stopped ? kOk : kUnavailable;
}

// The PC's modem as Android's RIL sees it: the answers to its first questions (diagnostics; the
// card's and the device's numbers are not shown).
// What the store's SMS-DELIVER PDU (hex, with the service centre part) is: the service centre's
// time stamp ("YYYY-MM-DD hh:mm:ss") and its kind from the user data header - "text", "MMS
// notice" (WAP push to port 2948), "port N", with "part i/n" for a piece of a longer one. Empty
// for other PDUs. Neither the sender nor the text is read.
struct DeliverInfo {
    std::wstring time, kind;
};

DeliverInfo Describe(const std::string& hex) {
    std::vector<unsigned> octets;
    for (std::size_t i = 0; i + 1 < hex.size(); i += 2) {
        unsigned value = 0;
        std::from_chars(hex.data() + i, hex.data() + i + 2, value, 16);
        octets.push_back(value);
    }
    auto at = [&](std::size_t i) { return i < octets.size() ? octets[i] : 0u; };
    std::size_t pos = 1 + at(0);  // past the service centre
    const unsigned first = at(pos);
    if ((first & 0x03) != 0) return {};  // not an SMS-DELIVER
    pos += 1;
    pos += 2 + (at(pos) + 1) / 2;  // the sender: its length in digits, its type, its digits
    pos += 2;                      // protocol identifier, data coding
    if (pos + 8 > octets.size()) return {};
    auto field = [&](std::size_t i) { const unsigned o = at(pos + i); return (o & 0x0F) * 10 + (o >> 4); };  // swapped semi-octets
    DeliverInfo info;
    info.time = std::format(L"20{:02}-{:02}-{:02} {:02}:{:02}:{:02}", field(0), field(1), field(2), field(3), field(4), field(5));
    pos += 7 + 1;  // the time stamp, the user data length
    info.kind = L"text";
    if (first & 0x40) {  // a user data header: information elements (23.040 9.2.3.24)
        const std::size_t end = pos + 1 + at(pos);
        std::wstring part;
        for (std::size_t ie = pos + 1; ie + 1 < end && ie + 1 < octets.size(); ie += 2 + at(ie + 1)) {
            const unsigned id = at(ie);
            if (id == 0x00) part = std::format(L" part {}/{}", at(ie + 4), at(ie + 3));       // 8-bit reference
            else if (id == 0x08) part = std::format(L" part {}/{}", at(ie + 5), at(ie + 4));  // 16-bit reference
            else if (id == 0x05) {
                const unsigned port = at(ie + 2) << 8 | at(ie + 3);
                info.kind = port == 2948 ? L"MMS notice" : std::format(L"port {}", port);
            } else if (id == 0x04) {
                info.kind = std::format(L"port {}", at(ie + 2));
            }
        }
        info.kind += part;
    }
    return info;
}

int NfcCheck(Console& con) {
    const Nfc::Scan scan = Nfc::Inspect();
    if (scan.error != SCARD_S_SUCCESS) {
        con.Line(std::format(L"PC/SC could not enumerate readers (error 0x{:08X})", static_cast<unsigned long>(scan.error)));
        return kUnavailable;
    }
    if (scan.readers.empty()) {
        con.Line(L"PC/SC reports no smart-card readers");
        return kUnavailable;
    }

    bool connected = false;
    for (const Nfc::Reader& reader : scan.readers) {
        con.Line(std::format(L"Reader  {}", reader.name));
        if (reader.error != SCARD_S_SUCCESS) {
            con.Line(std::format(L"  No connected card or connection failed (PC/SC 0x{:08X})",
                                 static_cast<unsigned long>(reader.error)));
            continue;
        }
        connected = true;
        const wchar_t* protocol = reader.protocol == SCARD_PROTOCOL_T0 ? L"T=0"
                                  : reader.protocol == SCARD_PROTOCOL_T1 ? L"T=1"
                                                                         : L"unknown";
        con.Line(std::format(L"  Protocol  {}", protocol));
        std::wstring atr;
        for (const std::uint8_t byte : reader.atr) {
            if (!atr.empty()) atr += L' ';
            atr += std::format(L"{:02X}", static_cast<unsigned>(byte));
        }
        con.Line(std::format(L"  ATR       {}", atr.empty() ? L"(not available)" : atr));
    }
    return connected ? kOk : kUnavailable;
}

int ModemCheck(Console& con) {
    const auto modem = Tel::Modem::Open();
    if (!modem) {
        con.Line(L"Modem  none (no mobile broadband modem on this PC): Android shows no SIM");
        return kUnavailable;
    }
    // The message store, as the bridge sees it when Android connects (no sender, no text).
    modem->Start({});
    if (const auto stored = modem->ReadStore(false, 15'000)) {
        con.Line(std::format(L"Messages in the modem  {}", stored->size()));
        for (const Tel::StoredMessage& message : *stored) {
            static constexpr const wchar_t* kStatus[] = {L"unread", L"read", L"draft", L"sent"};
            const DeliverInfo info = Describe(message.pdu);
            con.Line(std::format(L"  #{:<3} {:<7} {:<19}  {:>3} octets  {}", message.index, kStatus[static_cast<int>(message.status)],
                                 info.time.empty() ? std::wstring(L"-") : info.time, message.pdu.size() / 2, info.kind));
        }
    } else {
        con.Line(L"Messages in the modem  no answer from the message store");
    }
    modem->Stop();
    Tel::AtModem at(*modem);
    for (const char* command : {"AT+CPIN?", "AT+COPS=3,0;+COPS?;+COPS=3,2;+COPS?", "AT+CREG=2", "AT+CREG?", "AT+CSQ", "AT+CSCA?",
                                "AT+CRSM=192,28589,0,0,15", "AT+CRSM=176,28589,0,0,4", "ATD123;"}) {
        const Tel::AtModem::Reply reply = at.Command(command);
        std::wstring answer;
        for (const std::string& line : reply.lines) answer += (answer.empty() ? L"" : L" | ") + FromUtf8(line);
        con.Line(std::format(L"{:<40} {}", FromUtf8(command), answer));
    }
    return kOk;
}

// Root for Android apps (every request confirmed with Windows Hello): show or switch the setting.
int Elevation(Console& con, const Args& args) {
    if (args.positional.empty()) {
        con.Line(std::format(L"Root for Android apps  {}", Host::ElevationEnabled() ? L"on (every request is confirmed with Windows Hello)" : L"off"));
        con.Line(std::format(L"su for root apps       {}", Host::ElevationSuEnabled() ? L"on (apps see su, a link to 0)" : L"off"));
        const auto stored = Core::Magisk::Verified();
        con.Line(std::format(L"Magisk mode            {}{}", Host::MagiskEnabled() ? L"on" : L"off",
                             stored ? L" (Magisk " + stored->version + L" kept for Android)" : std::wstring()));
        const std::optional<bool> inAndroid = Host::MagiskInAndroid();
        con.Line(std::format(L"Magisk in Android      {}", !inAndroid ? L"waiting for Android to confirm the change" : *inAndroid ? L"on from its next start" : L"off"));
        return kOk;
    }
    if (Lower(args.positional[0]) == L"magisk") {
        const std::wstring value = args.positional.size() > 1 ? Lower(args.positional[1]) : std::wstring();
        if (value != L"on" && value != L"off") {
            con.Err(L"elevation magisk: on or off\n");
            return kUsage;
        }
        if (value == L"on") {
            if (!Signature::OfficialFeatures()) {
                con.Status(Level::Error, L"Magisk mode is only in the official (signed) WSA-Next");
                return kUnavailable;
            }
            auto release = Core::Magisk::Latest({});
            if (!release) {
                con.Status(Level::Error, release.error());
                return kUnavailable;
            }
            const auto stored = Core::Magisk::Verified();
            const bool kept = stored && stored->sha256 == release->sha256;  // Download skips it
            const std::wstring phase = std::format(L"Magisk {}", release->version);
            con.set_progress_enabled(!args.noProgress);
            auto r = Core::Magisk::Download(
                *release,
                [&](std::uint64_t done, std::uint64_t total) {
                    if (total)
                        con.Progress(phase, static_cast<double>(done) / static_cast<double>(total),
                                     std::format(L"{} / {}", FormatBytes(done), FormatBytes(total)));
                },
                [&](std::wstring text) { con.Status(Level::Info, text); }, {});
            con.EndProgress();
            if (!r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            con.Status(Level::Success, std::format(L"Magisk {} {} (SHA-256 {})", release->version,
                                                   kept ? L"is already here, checked" : L"downloaded from GitHub and checked", release->sha256));
        }
        if (auto r = Host::SetMagiskEnabled(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        if (value == L"on" && !Host::ElevationEnabled()) con.Status(Level::Warning, L"root for Android apps is off: Magisk mode starts once it is on");
        con.Status(Level::Success, value == L"on" ? L"Magisk mode is on: Android starts Magisk from its next start (\"stop\" restarts it now)"
                                                  : L"Magisk mode is off: Android drops Magisk at its next start (\"stop\" restarts it now)");
        return kOk;
    }
    if (Lower(args.positional[0]) == L"su") {
        const std::wstring value = args.positional.size() > 1 ? Lower(args.positional[1]) : std::wstring();
        if (value != L"on" && value != L"off") {
            con.Err(L"elevation su: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetElevationSuEnabled(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"su for root apps is on (while root for Android apps is on)" : L"su for root apps is off");
        return kOk;
    }
    const std::wstring value = Lower(args.positional[0]);
    if (value != L"on" && value != L"off") {
        con.Err(L"elevation: on or off\n");
        return kUsage;
    }
    const bool enable = value == L"on";
    if (enable && !Signature::OfficialFeatures()) {
        con.Status(Level::Error, L"root for Android apps is only in the official (signed) WSA-Next");
        return kUnavailable;
    }
    if (enable && Bio::CheckAvailability() != Bio::HelloStatus::Available)
        con.Status(Level::Warning, L"Windows Hello is not set up for this account: requests will be refused until it is");
    if (auto r = Host::SetElevationEnabled(enable); !r) {
        con.Status(Level::Error, r.error());
        return kFailed;
    }
    con.Status(Level::Success, enable ? L"root for Android apps is on: apps ask with the command 0, Windows Hello decides"
                                      : L"root for Android apps is off");
    return kOk;
}

}  // namespace

std::wstring SourceUrl(const std::wstring& source) {
    const std::wstring s = Lower(source);
    if (s == L"github") return std::format(L"https://github.com/{}/releases/download/{}/{}", Config::kGitHubRepo, Config::kComponentsTag, Config::kManifestAsset);
    if (s == L"mirror") return Config::kMirrorManifest;
    if (s == L"local" || s.empty()) return Config::kLocalManifest;
    return source;
}

std::wstring HelpText() {
    return std::format(
        L"{0} {1} - Windows Subsystem for Android with Android 15\n"
        L"\n"
        L"Usage: {2} <command> [options]   (no command: graphical interface)\n"
        L"\n"
        L"Commands:\n"
        L"  status               Windows, Virtual Machine Platform, developer mode, installed WSA\n"
        L"  check                read the release manifest and show what would be downloaded\n"
        L"  install              download, verify, unpack and register WSA-Next (administrator)\n"
        L"  uninstall            remove WSA-Next; Android apps and data stay for the next installation\n"
        L"  uninstall --all      remove everything: also Android apps and data, their Start menu entries\n"
        L"                       and associations, WSA-Next's settings; developer mode and Virtual Machine\n"
        L"                       Platform are turned off again if WSA-Next turned them on (administrator)\n"
        L"                       Installed with WSA-Next Setup (WSA-Next.msi): Windows Installer removes it\n"
        L"  bluetooth            give Android the PC's Bluetooth adapter until Ctrl+C (administrator)\n"
        L"  bluetooth --list-vms what the Host Compute Service reports (diagnostics)\n"
        L"  hello                bridge Windows Hello (fingerprint/PIN) to Android until Ctrl+C (administrator)\n"
        L"  hello --check        check whether Windows Hello is configured for this Windows account\n"
        L"  hello --test         prompt Windows Hello right now to verify the reader/PIN\n"
        L"  hello remember [off|5|30|lock] [--yes]\n"
        L"                       let Android apps that ask for a fingerprint in without asking again for 5 or\n"
        L"                       30 minutes, or until Windows is locked, after one Windows Hello confirmation\n"
        L"                       (off by default; locking Windows always ends it; root still asks every time)\n"
        L"  modem                the PC's modem as Android sees it: SIM, network, signal, SMS centre (diagnostics)\n"
        L"  nfc                  inspect Windows PC/SC smart-card readers and show a connected card ATR (read-only)\n"
        L"  elevation [on|off]   root for Android apps: an app runs \"0 [command]\" (root is uid 0) and Windows\n"
        L"                       Hello confirms every request on this PC (off by default)\n"
        L"  elevation su on|off  also offer root apps the name they look for, su (a link to 0)\n"
        L"  elevation magisk on|off\n"
        L"                       root through the official Magisk instead (downloaded from topjohnwu's GitHub\n"
        L"                       releases and checked): su for the apps granted in Magisk, Zygisk, modules\n"
        L"  share-folders [on|off]\n"
        L"                       WSA's Share user folders: Android shows your Windows user folder as\n"
        L"                       /sdcard/Windows (off by default; from Android's next start)\n"
        L"  install-apk <file>   install or update an Android app from an .apk, .apks or .apkm (split APKs) or\n"
        L"                       .xapk file (with its OBB game data) through the background host: no developer\n"
        L"                       mode, no adb; Android is started when it is not running\n"
        L"  apk-info <file>      what install-apk would install from that file: the app, its APKs and OBBs\n"
        L"  developer-mode [on|off|settings]\n"
        L"                       WSA's developer mode (adb at 127.0.0.1:58526): on/off from Android's next\n"
        L"                       start; settings opens WSA Settings' page, which switches it at once\n"
        L"  memory [default|<GB>]\n"
        L"                       the memory of WSA's VM (WSA's own setting), from Android's next start\n"
        L"  gles31 [on|off]      OpenGL ES 3.1 for Android apps (experimental, off by default; from Android's\n"
        L"                       next start): OpenGL ES on ANGLE's Vulkan backend\n"
        L"  vulkan-apps [on|off] Vulkan for Android apps (experimental, off by default; from Android's next\n"
        L"                       start), on WSA's own D3D12 path (WSA's Vulkan driver option); for games and\n"
        L"                       benchmarks: Chrome then draws through it too, and on non-Intel GPUs its\n"
        L"                       videos stay black\n"
        L"  apps                 the apps installed by the user: name, package, version code\n"
        L"  uninstall-apk <package> --yes\n"
        L"                       remove such an app (with its data)\n"
        L"  clear-data <package> --yes\n"
        L"                       clear an app's data, as Android's Settings > Apps > Storage does\n"
        L"  backup <folder>      copy Android's data (apps, accounts, files) into a new folder there; WSA\n"
        L"                       stops while its disks are copied (administrator)\n"
        L"  restore <folder> --yes\n"
        L"                       put such a backup in place of Android's data; the replaced data stays in\n"
        L"                       LocalCache\\WSA-Next data before restore until the next restore (administrator)\n"
        L"  discard-previous --yes\n"
        L"                       delete that replaced data once the restored Android works\n"
        L"  launch               start Android (the Play Store, or Android's Settings)\n"
        L"  settings             open Android's own settings (networks, the SIM, apps, storage)\n"
        L"  register             register this PC with Google Play: the background host copies the device\n"
        L"                       ID and opens Google's page (Android is started first when it has not\n"
        L"                       handed the ID over yet)\n"
        L"  stop                 stop WSA and free its memory, nothing is removed; it starts again\n"
        L"                       with the next Android app (administrator)\n"
        L"  auto-stop [on|off]   stop WSA as soon as the last Android window closes (off by default: WSA\n"
        L"                       stops on its own after a while; music and Bluetooth audio from apps without\n"
        L"                       a window would end too)\n"
        L"  keymapper [on|off]   keys and the mouse as fingers for games that have a key map (on by\n"
        L"                       default; F12 in the game turns its key map on and off)\n"
        L"  android-drive [on|off]\n"
        L"                       Android's storage (/sdcard) as a drive in Windows while WSA runs (off by\n"
        L"                       default; Windows 11 24H2 or later)\n"
        L"  windows-folders [drives on|off | add <folder> | remove <folder>]\n"
        L"                       Windows drives and folders in Android while WSA runs: every local drive\n"
        L"                       (off by default) at /sdcard/PC/C, /sdcard/PC/D..., and the folders added\n"
        L"                       at /sdcard/PC/<name>, with your rights but not an administrator's\n"
        L"  share [--package <package>] <file>...\n"
        L"                       hand files to an Android app as Android shares files (a menu of the\n"
        L"                       apps without --package; Explorer: Send to > Android app)\n"
        L"  apps-in-windows [on|off]\n"
        L"                       Android apps in the Start menu and in Settings > Apps (on by default;\n"
        L"                       off: they stay installed in Android and in WSA-Next's apps panel)\n"
        L"  apps-folder [<name>|off]\n"
        L"                       keep the Start menu entries of Android apps in one Start menu folder\n"
        L"                       (none by default; off: back in the Start menu itself)\n"
        L"  verify [folder]      check that the installed Android is an official release, unchanged\n"
        L"  version              print the version\n"
        L"  lng-export <file>    write the English strings (start of a translation)\n"
        L"  lng-check [file]     coverage and placeholder check of language files\n"
        L"  msi stop-hosts | msi uninstall <SID> [--all]\n"
        L"                       used by WSA-Next Setup (LocalSystem): stop the background host in every\n"
        L"                       session; remove WSA-Next as the user who removes Setup, without a second\n"
        L"                       UAC prompt\n"
        L"\n"
        L"Options:\n"
        L"  --source <s>         local (http://localhost/wsa-next), mirror (kvc.pl), github,\n"
        L"                       or the URL of a manifest.json\n"
        L"  --dir <folder>       install folder (default {3})\n"
        L"  --files-only         install: files only, do not touch the Windows registration\n"
        L"  --keep-downloads     install: keep the compressed downloads\n"
        L"  --older              install: go back to the source's release when it is older than the\n"
        L"                       installed one (without it, an older release is not installed)\n"
        L"  --yes                install: accept the questions (developer mode, Virtual Machine Platform,\n"
        L"                       replacing WSA from the Microsoft Store); uninstall: confirm\n"
        L"  --no-progress        no progress bar\n"
        L"\n"
        L"Exit codes: 0 ok, 1 failed, 2 usage, 3 unavailable, 4 canceled, 5 restart Windows to finish\n",
        Config::kAppTitle, Config::kAppVersion, Config::kExeName, Core::DefaultFolder().wstring());
}

// An Android app from an .apk, .apks, .apkm or .xapk file, through the background host (or, elevated,
// straight to Android).
int InstallApk(Console& con, const Args& args) {
    auto bundle = Apk::Bundle::Open(args.positional[0]);
    if (!bundle) {
        con.Status(Level::Error, bundle.error());
        return kFailed;
    }
    con.Line(std::format(L"{}  {}  {} ({})", bundle->label, bundle->package, bundle->versionName, bundle->versionCode));
    con.Line(std::format(L"{} APK file(s), {} expansion file(s), {}", bundle->ApkCount(), bundle->ObbCount(), FormatBytes(bundle->TotalBytes())));
    if (!IsElevated() && !Apk::HostListening()) {
        con.Status(Level::Error, Text::Get(IDS_APK_NO_HOST));
        return kUnavailable;
    }
    bool known = false;
    if (const auto installed = Apk::QueryInstalled(bundle->package, known)) {
        con.Line(Text::Format(IDS_APK_INSTALLED_VERSION, std::format(L"{} ({})", installed->name, installed->code)));
        if (bundle->versionCode < installed->code) {
            con.Status(Level::Error, Text::Get(IDS_APK_OLDER_TEXT));
            return kFailed;
        }
    }
    con.set_progress_enabled(!args.noProgress);
    bool bar = false;
    std::optional<Apk::Stage> last;
    auto result = Apk::Install(
        *bundle,
        [&](Apk::Stage stage, std::uint64_t done, std::uint64_t total) {
            if (stage == Apk::Stage::Sending && total) {
                con.Progress(L"Sending", static_cast<double>(done) / static_cast<double>(total), std::format(L"{} / {}", FormatBytes(done), FormatBytes(total)));
                bar = true;
            } else if (stage != last) {
                if (bar) con.EndProgress();
                bar = false;
                con.Status(Level::Info, Text::Get(stage == Apk::Stage::StartingAndroid ? IDS_APK_STARTING
                                                  : stage == Apk::Stage::Installing   ? IDS_APK_PM
                                                                                      : IDS_APK_CONNECTING));
            }
            last = stage;
        },
        {});
    if (bar) con.EndProgress();
    if (!result) {
        con.Status(Level::Error, result.error());
        return kFailed;
    }
    con.Status(Level::Success, Text::Format(IDS_APK_DONE, bundle->label));
    return kOk;
}

int Run(int argc, wchar_t** argv) {
    Console con;
    Text::Use(L"en");
    Args args;
    if (argc > 1 && IsHelp(argv[1])) {
        con.Out(HelpText());
        return kOk;
    }
    if (auto error = Parse(std::span<wchar_t*>(argv + 1, static_cast<std::size_t>(argc - 1)), args)) {
        con.Err(*error + L"\n\n");
        con.Out(HelpText());
        return kUsage;
    }
    // Package manager and WMI calls need COM (multithreaded: their async operations block).
    const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    struct ComExit {
        HRESULT hr;
        ~ComExit() { if (SUCCEEDED(hr)) CoUninitialize(); }
    } comExit{com};

    if (args.command == L"version") {
        con.Line(std::format(L"{} {}", Config::kAppTitle, Config::kAppVersion));
        return kOk;
    }
    if (args.command == L"status") return Status(con, args);
    if (args.command == L"check") return Check(con, args);
    if (args.command == L"install") return Install(con, args);
    if (args.command == L"uninstall") return Uninstall(con, args);
    if (args.command == L"bluetooth") return Bluetooth(con, args);
#ifdef _DEBUG
    if (args.command == L"touch") return TouchTest(con, args);
#endif
    if (args.command == L"hello") return Hello(con, args);
    if (args.command == L"elevation") return Elevation(con, args);
    if (args.command == L"auto-stop") {
        // Stop WSA when the last Android window closes: the background host follows Android's windows.
        if (args.positional.empty()) {
            con.Line(std::format(L"Stop WSA with the last Android window  {}", Host::StopWithLastWindowEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"auto-stop: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetStopWithLastWindow(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"WSA stops when the last Android window closes (the background host follows them)"
                                                  : L"WSA stops on its own again (\"As needed\": after a while without activity)");
        return kOk;
    }
    if (args.command == L"keymapper") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Keymapper for games  {}  (key maps: {})", Host::KeymapperEnabled() ? L"on" : L"off",
                                 Keymap::ProfileFolder().wstring()));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"keymapper: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetKeymapper(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"keys and the mouse play games that have a key map" : L"the keymapper is off");
        return kOk;
    }
    if (args.command == L"android-drive") {
        // #90: Android's storage as a drive in Windows (host/Share.h).
        if (args.positional.empty()) {
            const std::wstring letter = Host::AndroidDriveLetter();
            con.Line(std::format(L"Android's storage as a drive  {}{}", Host::AndroidDriveEnabled() ? L"on" : L"off",
                                 letter.empty() ? std::wstring() : L"  (" + letter + L")"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"android-drive: on or off\n");
            return kUsage;
        }
        if (value == L"on" && !Host::AndroidDriveSupported()) {
            con.Status(Level::Error, L"Android's storage as a drive needs Windows 11 24H2 or later (SMB on a port of its own)");
            return kFailed;
        }
        if (auto r = Host::SetAndroidDrive(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Android's storage is a drive in Windows while WSA runs" : L"Android's drive is off");
        return kOk;
    }
    if (args.command == L"windows-folders") {
        // The other direction of #90: Windows drives and folders in Android (host/Folders.h).
        const std::wstring action = args.positional.empty() ? std::wstring() : Lower(args.positional[0]);
        if (action.empty()) {
            con.Line(std::format(L"Windows drives in Android  {}", Host::WindowsDrivesEnabled() ? L"on" : L"off"));
            for (const Host::WindowsShare& share : Host::WindowsShares())
                con.Line(std::format(L"  /sdcard/PC/{}  =  {}", share.name, share.path));
            return kOk;
        }
        Result<> r;
        std::wstring done;
        const std::wstring value = args.positional.size() == 2 ? Lower(args.positional[1]) : std::wstring();
        if (action == L"drives" && (value == L"on" || value == L"off")) {
            r = Host::SetWindowsDrives(value == L"on");
            done = value == L"on" ? L"the PC's drives are in Android at /sdcard/PC while WSA runs" : L"the PC's drives are no longer in Android";
        } else if (action == L"add" && args.positional.size() == 2) {
            r = Host::AddWindowsFolder(args.positional[1]);
            done = args.positional[1] + L" is in Android at /sdcard/PC while WSA runs";
        } else if (action == L"remove" && args.positional.size() == 2) {
            r = Host::RemoveWindowsFolder(args.positional[1]);
            done = args.positional[1] + L" is no longer in Android";
        } else {
            con.Err(L"windows-folders: drives on|off, add <folder> or remove <folder>\n");
            return kUsage;
        }
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, done);
        return kOk;
    }
    if (args.command == L"apps-in-windows") {
        // #51: Android apps in the Start menu and Settings > Apps, or kept out by the background host.
        if (args.positional.empty()) {
            con.Line(std::format(L"Android apps in the Start menu and Settings  {}", Host::AppsInWindowsEnabled() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"apps-in-windows: on or off\n");
            return kUsage;
        }
        if (auto r = Host::SetAppsInWindows(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Android apps are in the Start menu and Settings again"
                                                  : L"Android apps stay out of the Start menu and Settings (still installed in Android, "
                                                    L"and in WSA-Next's apps panel)");
        return kOk;
    }
    if (args.command == L"apps-folder") {
        // #53: the Start menu entries of Android apps in a folder of their own.
        if (args.positional.empty()) {
            const std::wstring name = Host::AppsFolder();
            con.Line(std::format(L"Start menu folder of Android apps  {}", name.empty() ? std::wstring(L"none") : name));
            return kOk;
        }
        std::wstring name;  // a name with spaces may come quoted or as several words
        for (const auto& word : args.positional) name += (name.empty() ? L"" : L" ") + word;
        if (Lower(name) == L"off") name.clear();
        if (auto r = Host::SetAppsFolder(name); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, name.empty() ? std::wstring(L"the Start menu entries of Android apps are in the Start menu itself again")
                                                : std::format(L"the Start menu entries of Android apps go to the folder \"{}\"", name));
        return kOk;
    }
    if (args.command == L"share-folders") {
        if (args.positional.empty()) {
            con.Line(std::format(L"Share user folders  {}", Install::UserFolderSharing() ? L"on (Android shows them as /sdcard/Windows)" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(L"share-folders: on or off\n");
            return kUsage;
        }
        if (auto r = Install::SetUserFolderSharing(value == L"on"); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, value == L"on" ? L"Windows user folders are shared with Android from its next start (\"stop\" restarts it now)"
                                                  : L"Windows user folders are no longer shared from Android's next start (\"stop\" restarts it now)");
        return kOk;
    }
    if (args.command == L"discard-previous") {
        const std::uint64_t bytes = Core::Backup::PreviousBytes();
        if (bytes == 0) {
            con.Status(Level::Info, L"no data from before a restore is kept");
            return kOk;
        }
        if (!args.yes) {
            con.Status(Level::Error, std::format(L"{} from before the last restore is kept in {}: add --yes to delete it", FormatBytes(bytes),
                                                 (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring()));
            return kUsage;
        }
        if (auto r = Core::Backup::DiscardPrevious(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Format(IDS_LOG_DISCARDED, FormatBytes(bytes)));
        return kOk;
    }
    if (args.command == L"backup" || args.command == L"restore") {
        const bool restore = args.command == L"restore";
        if (args.positional.size() != 1) {
            con.Err(std::format(L"{} needs a folder\n", args.command));
            return kUsage;
        }
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        if (restore) {
            const auto info = Core::Backup::Read(args.positional[0]);
            if (!info) {
                con.Status(Level::Error, Text::Format(IDS_BACKUP_NOT_ONE, args.positional[0]));
                return kFailed;
            }
            con.Line(std::format(L"Backup of {} (Android {}, {})", info->created, info->release, FormatBytes(info->bytes)));
            if (!args.yes) {
                con.Status(Level::Error, L"restoring replaces Android's data: add --yes to confirm");
                return kUsage;
            }
        }
        con.set_progress_enabled(!args.noProgress);
        const auto progress = [&](const Core::Progress& p) {
            if (p.total) con.Progress(p.phase, static_cast<double>(p.done) / static_cast<double>(p.total), std::format(L"{} / {}", FormatBytes(p.done), FormatBytes(p.total)));
        };
        if (restore) {
            auto r = Core::Backup::Restore(args.positional[0], progress, {});
            con.EndProgress();
            if (!r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            con.Status(Level::Success, Text::Format(IDS_LOG_RESTORE_DONE, (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring()));
            return kOk;
        }
        const Core::InstalledState state = Core::ReadState(Core::DefaultFolder());
        auto r = Core::Backup::Save(args.positional[0], state.version, progress, {});
        con.EndProgress();
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        const auto info = Core::Backup::Read(*r);
        con.Status(Level::Success, Text::Format(IDS_LOG_BACKUP_DONE, r->wstring(), FormatBytes(info ? info->bytes : 0)));
        return kOk;
    }
    if (args.command == L"developer-mode") {
        // WSA's developer mode (adb at 127.0.0.1:58526): shown, switched without restarting Android
        // (the setting, applied to a running Android at once, adb relayed by the background host), or
        // WSA Settings' developer page opened (WSA's own switch, on the same setting).
        if (args.positional.empty()) {
            con.Line(std::format(L"Developer mode (adb {}): {}", Install::kAdbAddress, Install::DeveloperMode() ? L"on" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value == L"settings") {
            if (auto r = Install::OpenWsaDeveloperSettings(); !r) {
                con.Status(Level::Error, r.error());
                return kFailed;
            }
            return kOk;
        }
        if (value != L"on" && value != L"off") {
            con.Err(L"developer-mode takes on, off or settings\n");
            return kUsage;
        }
        const bool enable = value == L"on";
        const auto r = Host::SetDeveloperMode(enable);
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, enable ? Text::Format(IDS_LOG_DEV_MODE_ON, Install::kAdbAddress) : Text::Get(IDS_LOG_DEV_MODE_OFF));
        if (!*r && Guest::FindWsaVm()) con.Line(L"Android takes it at its next start (it is still starting, or its release predates the switch).");
        return kOk;
    }
    if (args.command == L"memory") {
        // WSA's VM memory: shown, or set in GB ("default": WSA's own choice).
        if (args.positional.empty()) {
            const std::uint64_t bytes = Install::VmMemory();
            con.Line(std::format(L"Memory for Android: {}", bytes ? FormatBytes(bytes) : std::wstring(L"WSA's default")));
            return kOk;
        }
        const std::wstring value = args.positional[0];
        std::uint64_t bytes = 0;
        if (value != L"default") {
            wchar_t* end = nullptr;
            const unsigned long long gb = std::wcstoull(value.c_str(), &end, 10);
            MEMORYSTATUSEX status{sizeof status};
            if (!end || *end || gb < 2 || !GlobalMemoryStatusEx(&status) || (gb << 30) + (4ULL << 30) > status.ullTotalPhys) {
                con.Err(L"memory takes \"default\" or a size in GB that leaves Windows 4 GB\n");
                return kUsage;
            }
            bytes = gb << 30;
        }
        if (auto r = Install::SetVmMemory(bytes); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, bytes ? Text::Format(IDS_LOG_MEMORY, FormatBytes(bytes)) : Text::Get(IDS_LOG_MEMORY_DEFAULT));
        return kOk;
    }
    if (args.command == L"gles31" || args.command == L"vulkan-apps") {
        // OpenGL ES 3.1 / Vulkan for Android apps (experimental): shown, or switched from Android's
        // next start ("stop" restarts it now; the window restarts a running Android itself).
        const bool gles = args.command == L"gles31";
        if (args.positional.empty()) {
            if (gles) con.Line(std::format(L"OpenGL ES  {}", Install::Gles31() ? L"3.1 (experimental)" : L"3.0"));
            else con.Line(std::format(L"Vulkan for apps  {}", Install::VulkanForApps() ? L"on (experimental)" : L"off"));
            return kOk;
        }
        const std::wstring value = Lower(args.positional[0]);
        if (value != L"on" && value != L"off") {
            con.Err(std::format(L"{}: on or off\n", args.command));
            return kUsage;
        }
        const bool on = value == L"on";
        if (auto r = gles ? Install::SetGles31(on) : Install::SetVulkanForApps(on); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, Text::Get(gles ? (on ? IDS_LOG_GLES31_ON : IDS_LOG_GLES31_OFF)
                                                  : (on ? IDS_LOG_VULKAN_APPS_ON : IDS_LOG_VULKAN_APPS_OFF)));
        if (Guest::FindWsaVm()) con.Line(L"Android is running: \"stop\" restarts it now.");
        return kOk;
    }
    if (args.command == L"apps") {
        if (!IsElevated() && !Apk::HostListening()) {
            con.Status(Level::Error, Text::Get(IDS_APK_NO_HOST));
            return kUnavailable;
        }
        auto apps = Apk::ListApps({});
        if (!apps) {
            con.Status(Level::Error, apps.error());
            return kFailed;
        }
        for (const Apk::AppEntry& app : *apps)
            con.Line(std::format(L"{:<32} {:<48} {}", app.label.empty() ? L"-" : app.label, app.package, app.versionCode));
        con.Line(std::format(L"{} app(s) installed by the user", apps->size()));
        // Android runs now: the Start menu and "Installed apps" lose what WsaClient left of removed apps (#40).
        auto launcher = Apk::LauncherApps();
        Apk::ReconcileLauncherApps(launcher, {});
        return kOk;
    }
    if (args.command == L"uninstall-apk" || args.command == L"clear-data") {
        const bool clear = args.command == L"clear-data";
        if (args.positional.size() != 1) {
            con.Err(std::format(L"{} needs a package name (see: apps)\n", args.command));
            return kUsage;
        }
        if (!args.yes) {
            con.Status(Level::Error, std::format(L"{} {}: add --yes to confirm", clear ? L"clearing the data of" : L"removing", args.positional[0]));
            return kUsage;
        }
        if (!IsElevated() && !Apk::HostListening()) {
            con.Status(Level::Error, Text::Get(IDS_APK_NO_HOST));
            return kUnavailable;
        }
        auto r = clear ? Apk::ClearAppData(args.positional[0], {}) : Apk::UninstallApp(args.positional[0], {});
        if (!r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        con.Status(Level::Success, std::format(L"{}: {}", args.positional[0], *r));
        return kOk;
    }
    if (args.command == L"apk-info") {
        if (args.positional.size() != 1) {
            con.Err(L"apk-info needs an .apk, .apks, .apkm or .xapk file\n");
            return kUsage;
        }
        auto bundle = Apk::Bundle::Open(args.positional[0]);
        if (!bundle) {
            con.Status(Level::Error, bundle.error());
            return kFailed;
        }
        con.Line(std::format(L"Name      {}\nPackage   {}\nVersion   {} ({})", bundle->label, bundle->package, bundle->versionName, bundle->versionCode));
        for (const Apk::Part& part : bundle->parts)
            con.Line(std::format(L"  {:<40} {:>12}  {}", part.name, FormatBytes(part.size), part.entry.empty() ? L"(the file)" : FromUtf8(part.entry)));
        return kOk;
    }
    if (args.command == L"install-apk") {
        if (args.positional.size() != 1) {
            con.Err(L"install-apk needs an .apk, .apks, .apkm or .xapk file\n");
            return kUsage;
        }
        return InstallApk(con, args);
    }
    if (args.command == L"modem") return ModemCheck(con);
    if (args.command == L"nfc") return NfcCheck(con);
    if (args.command == L"verify") {
        // The background host's check, run here: the WSA package folder (or the given one).
        fs::path folder;
        if (!args.positional.empty()) folder = args.positional[0];
        else if (const auto package = Install::FindWsa()) folder = package->location;
        using Core::Release::State;
        const State state = Core::Release::VerifyInstalled(folder, {});
        con.Line(std::format(L"Folder  {}", folder.empty() ? std::wstring(L"(WSA not installed)") : folder.wstring()));
        switch (state) {
        case State::Official: con.Status(Level::Success, L"official WSA-Next release, unchanged"); return kOk;
        case State::Modified: con.Status(Level::Error, L"official release, but its Android files were changed after installing"); return kFailed;
        case State::Missing: con.Status(Level::Error, L"WSA is not installed"); return kUnavailable;
        default: con.Status(Level::Error, L"not an official WSA-Next release (no valid publisher signature)"); return kFailed;
        }
    }
    if (args.command == L"stop") {
        if (!IsElevated()) {
            con.Status(Level::Error, L"run this from an elevated (administrator) prompt");
            return kUnavailable;
        }
        switch (Install::Stop()) {
        case Guest::VmStop::ShutDown: con.Status(Level::Success, Text::Get(IDS_STATUS_WSA_STOPPED)); return kOk;
        case Guest::VmStop::Terminated: con.Status(Level::Warning, Text::Get(IDS_STATUS_WSA_TERMINATED)); return kOk;
        case Guest::VmStop::NotRunning: con.Status(Level::Info, Text::Get(IDS_STATUS_WSA_NOT_RUNNING)); return kOk;
        case Guest::VmStop::Failed: break;
        }
        con.Status(Level::Error, Text::Get(IDS_STATUS_WSA_STOP_FAILED));
        return kFailed;
    }
    if (args.command == L"share") {  // with files, main.cpp runs it without a console (gui/ShareMenu.h)
        con.Err(L"share needs one or more files: share [--package <package>] <file>...\n");
        return kUsage;
    }
    if (args.command == L"launch") {
        if (auto r = Install::LaunchAndroid(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        return kOk;
    }
    if (args.command == L"settings") {
        if (auto r = Install::LaunchAndroidSettings(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        return kOk;
    }
    if (args.command == L"register") {
        if (!RequestHostRegistration()) {
            con.Status(Level::Error, Text::Get(IDS_STATUS_REGISTER_NOHOST));
            return kFailed;
        }
        if (Settings::ReadDword(kGooglePlayIdKnownSetting, 0) != 0) {
            con.Status(Level::Success, Text::Get(IDS_STATUS_REGISTER));
            return kOk;
        }
        con.Status(Level::Info, Text::Get(IDS_STATUS_REGISTER_WAIT));
        if (auto r = Install::LaunchAndroid(); !r) {
            con.Status(Level::Error, r.error());
            return kFailed;
        }
        return kOk;
    }
    if (args.command == L"lng-export") {
        if (args.positional.size() != 1) {
            con.Err(L"lng-export needs a file name\n");
            return kUsage;
        }
        return Text::ExportTemplate(args.positional[0]) ? kOk : kFailed;
    }
    if (args.command == L"lng-check") {
        const auto reports = Text::Check(args.positional.empty() ? std::wstring() : args.positional[0]);
        int worst = kOk;
        for (const auto& r : reports) {
            con.Line(std::format(L"{} ({}): {}% translated, {} missing, {} unknown, {} broken placeholders", r.file, r.language.name,
                                 r.language.Coverage(), r.missing.size(), r.unknown.size(), r.placeholders.size()));
            if (!r.placeholders.empty() || !r.unknown.empty()) worst = kFailed;
        }
        return worst;
    }
    con.Err(std::format(L"unknown command {}\n\n", args.command));
    con.Out(HelpText());
    return kUsage;
}

}  // namespace WN::Cli
