// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: what is known about Windows and the release, what is possible right now,
// status and log.
#include "install/Package.h"
#include "install/Privacy.h"
#include "gui/Dialogs.h"
#include "gui/MainWindow.h"
#include "gui/MainWindowDetail.h"
#include "app/Cli.h"
#include "bluetooth/Bridge.h"
#include "bluetooth/Log.h"
#include "core/Backup.h"
#include "core/Release.h"
#include "core/Update.h"
#include "support/Signature.h"
#include "bluetooth/Scanner.h"
#include "host/Host.h"
#include "host/Share.h"
#include "core/Uninstall.h"
#include "support/Config.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <objbase.h>
#include <algorithm>
#include <format>

namespace WN::Ui {
using namespace MainWindowDetail;

std::wstring MainWindow::SourceKey() const {
    const std::wstring key = Settings::Read(L"Source", L"github");
    return key == L"local" || key == L"mirror" || key == L"custom" ? key : std::wstring(L"github");
}

std::wstring MainWindow::SourceUrl() const {
    const std::wstring key = SourceKey();
    return key == L"custom" ? Settings::Read(L"CustomManifest") : Cli::SourceUrl(key);
}

std::wstring MainWindow::SourceSummary() const {
    const std::wstring key = SourceKey();
    if (key == L"local") return Text::Format(IDS_SOURCE_LOCAL, Config::kLocalManifest);
    if (key == L"mirror") return Text::Format(IDS_SOURCE_MIRROR, Config::kMirrorManifest);
    if (key == L"custom") return Text::Format(IDS_SOURCE_CUSTOM, Settings::Read(L"CustomManifest"));
    return Text::Format(IDS_SOURCE_GITHUB, Config::kGitHubRepo);
}

std::wstring MainWindow::ComponentName(const Core::Component& c) const {
    static constexpr std::pair<std::wstring_view, UINT> kNames[] = {
        {L"system", IDS_COMPNAME_SYSTEM}, {L"system_ext", IDS_COMPNAME_SYSTEM_EXT}, {L"product", IDS_COMPNAME_PRODUCT},
        {L"vendor", IDS_COMPNAME_VENDOR}, {L"kernel", IDS_COMPNAME_KERNEL},         {L"initrd", IDS_COMPNAME_INITRD},
        {L"windows", IDS_COMPNAME_WINDOWS}, {L"wsapatch", IDS_COMPNAME_WSAPATCH},
    };
    for (const auto& [id, text] : kNames)
        if (c.id == id) return Text::Get(text);
    return c.id;
}

// Windows and the manifest are read on a worker (WMI, package manager and the network block).
// After a job the bar keeps showing its result; otherwise it slides while reading.
void MainWindow::Refresh(bool keepResult) {
    if (m_busy || m_refreshing) return;
    m_refreshing = true;
    if (!keepResult) m_progress = {};
    m_animStart = GetTickCount64();
    StartAnimation();
    SetStatus(Level::Info, Text::Get(IDS_STATUS_READING));
    UpdateControls();
    if (m_worker.joinable()) m_worker.join();
    HWND hwnd = m_hwnd;
    const std::wstring url = SourceUrl();
    m_worker = std::jthread([hwnd, url](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto msg = std::make_unique<RefreshMessage>();
        msg->system = Core::Inspect();
        msg->btAdapter = Bt::Scanner::AdapterAddress();
        msg->btAutostart = Host::AutostartEnabled();
        if (url.empty()) {
            msg->manifestError = Text::Get(IDS_CUSTOM_INVALID);
        } else if (auto m = Core::LoadManifest(url, stop)) {
            msg->manifest = std::move(*m);
        } else {
            msg->manifestError = m.error();
        }
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_REFRESHED, std::move(msg));
    });
}

void MainWindow::OnRefreshed(Core::SystemInfo system, std::optional<Core::Manifest> manifest, std::wstring error) {
    m_refreshing = false;
    m_system = std::move(system);
    m_manifest = std::move(manifest);
    m_manifestError = std::move(error);
    m_state = Core::ReadState(m_folder);
    if (m_manifest) {
        Log(Level::Info, Text::Format(IDS_LOG_MANIFEST, m_manifest->version, m_manifest->android, m_manifest->variant, m_manifest->source));
    } else {
        Log(Level::Error, Text::Format(IDS_STATUS_NO_MANIFEST, m_manifestError));
    }
    // A newer WSA-Next: the button left of "Support". What was found also goes to the background
    // host's icon (its dot), which reads it from the settings.
    m_appUpdate.clear();
    if (m_manifest) {
        if (const Core::AppRelease* app = Core::Update::NewerApp(*m_manifest)) {
            m_appUpdate = app->version;
            Log(Level::Info, Text::Format(IDS_TRAY_APP_AVAILABLE, app->version));
        }
        if (Core::Update::Record(*m_manifest, m_folder)) Host::Reload();
    }
    Log(Level::Info, Text::Format(IDS_LOG_WINDOWS, m_system->Version()));
    UpdatePlan();
    StatusFromPlan();
    Layout();  // the components card grows with the release
    UpdateControls();
    m_access.ChildrenChanged();
    // Nothing starts without the processor's virtualization: said once, with how to turn it on.
    if (m_system->virtualizationOff && !m_virtualizationTold) {
        m_virtualizationTold = true;
        Inform(m_hwnd, Text::Get(IDS_VIRT_OFF_TITLE), Text::Get(IDS_VIRT_OFF));
    }
}

void MainWindow::UpdatePlan() {
    m_plan = m_manifest && m_system ? Core::MakePlan(*m_manifest, m_state, *m_system, m_folder) : Core::Plan{};
    const bool installedBefore = !m_state.components.empty();
    const bool upToDate = installedBefore && m_plan.UpToDate();
    // An older release from the source is no update: nothing to do unless asked for (Roll back).
    const bool older = installedBefore && m_plan.older;
    const UINT label = !installedBefore ? IDS_BTN_INSTALL : older ? IDS_BTN_ROLLBACK : upToDate ? IDS_BTN_REINSTALL : IDS_BTN_UPDATE;
    SetWindowTextW(GetDlgItem(m_hwnd, CmdInstall), Text::Get(label).c_str());
    m_looks[CmdInstall].icon = label == IDS_BTN_REINSTALL ? Icon::Repair
                               : label == IDS_BTN_UPDATE  ? Icon::Sync
                               : label == IDS_BTN_ROLLBACK ? Icon::Undo
                                                           : Icon::Download;
    m_looks[CmdInstall].kind = upToDate || older ? ButtonKind::Standard : ButtonKind::Accent;
    m_looks[CmdLaunch].kind = upToDate || older ? ButtonKind::Accent : ButtonKind::Standard;
    InvalidateRect(GetDlgItem(m_hwnd, CmdInstall), nullptr, FALSE);
    InvalidateRect(GetDlgItem(m_hwnd, CmdLaunch), nullptr, FALSE);
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

void MainWindow::StatusFromPlan() {
    if (m_system && !m_system->Supported()) {
        SetStatus(Level::Error, Text::Format(IDS_STATUS_UNSUPPORTED, Text::Get(IDS_SYS_UNSUPPORTED)));
    } else if (!m_manifest) {
        SetStatus(Level::Error, Text::Get(IDS_STATUS_NO_RELEASE));  // the reason is shown in the card
    } else if (Core::Update::AppTooOld(*m_manifest)) {
        SetStatus(Level::Warning, Text::Format(IDS_APP_TOO_OLD, m_manifest->version, m_manifest->app->minimum));
    } else if (m_plan.UpToDate()) {
        SetStatus(Level::Success, Text::Format(IDS_STATUS_UPTODATE, m_manifest->version));
    } else if (!m_state.components.empty() && m_plan.older) {
        SetStatus(Level::Success, Text::Format(IDS_STATUS_NEWER, m_state.version, m_manifest->version));
    } else if (m_state.components.empty()) {
        SetStatus(Level::Info, Text::Format(IDS_STATUS_READY, m_manifest->version, FormatBytes(m_plan.downloadBytes)));
    } else {
        SetStatus(Level::Info, Text::Format(IDS_STATUS_UPDATE, m_manifest->version, FormatBytes(m_plan.downloadBytes)));
    }
}

bool MainWindow::Can(UINT command) const {
    const bool idle = !m_busy && !m_refreshing;
    switch (command) {
    case CmdInstall: return idle && m_manifest && m_system && m_system->Supported() && !Core::Update::AppTooOld(*m_manifest);
    case CmdUpdateApp: return idle && !m_appUpdate.empty();
    case CmdUpdateCheck: return Signature::OfficialFeatures();  // the background host looks
    case CmdCancel: return m_busy && !m_removing;
    case CmdUninstall: return idle && m_system && Core::Removable(m_folder, *m_system);
    case CmdBtStart: return !m_removing && m_btAdapter && !m_btRunning && Signature::OfficialFeatures();
    case CmdBtStop: return m_btRunning;
    case CmdBtToggle: return !m_removing && m_btAdapter != 0 && Signature::OfficialFeatures();
    case CmdBtAutostart: return !m_removing && m_btAdapter && Signature::OfficialFeatures();
    case CmdBtLog: { std::error_code ec; return std::filesystem::exists(Bt::LogFolder() / L"bluetooth.log", ec); }
    case CmdElevation: return !m_removing && Signature::OfficialFeatures();
    case CmdTray:
    case CmdStopWithLastWindow:
    case CmdKeymapper:  // the background host plays key maps
    case CmdAppsInWindows:  // and keeps Android apps out of Windows
    case CmdAppsFolder: return !m_removing && Signature::OfficialFeatures();  // or in their Start menu folder
    case CmdAndroidDrive: return !m_removing && Signature::OfficialFeatures() && Host::AndroidDriveSupported();  // SMB on its own port
    case CmdWindowsDrives:
    case CmdWindowsFolderAdd: return !m_removing && Signature::OfficialFeatures();  // the background host serves them
    case CmdHelloRememberOff: case CmdHelloRemember5: case CmdHelloRemember30: case CmdHelloRememberLock:
        return !m_removing && Signature::OfficialFeatures();
    // Magisk brings its own su: the link to 0 stays off while Magisk mode is on.
    case CmdElevationSu: return !m_removing && Signature::OfficialFeatures() && Host::ElevationEnabled() && !Host::MagiskEnabled();
    case CmdElevationMagisk: return !m_busy && Signature::OfficialFeatures() && Host::ElevationEnabled();
    case CmdShareFolders: return !m_busy && m_system && m_system->package;  // WSA's own option: any build
    case CmdInstallApk: return !m_busy && m_system && m_system->package;
    case CmdBackup:
    case CmdRestore: return !m_busy && m_system && m_system->package;
    case CmdDiscardPrevious: return !m_busy && Core::Backup::PreviousBytes() > 0;
    case CmdOpenSharedFolder: return m_system && m_system->package && Install::UserFolderSharing();
    case CmdDeveloperMode: return !m_busy && m_system && m_system->package;
    case CmdCopyAdb: return m_system && m_system->package && Install::DeveloperMode();
    case CmdMemoryDefault: return !m_busy && m_system && m_system->package;
    case CmdGles31:
    case CmdVulkanApps: return !m_busy && m_system && m_system->package;
    case CmdMemory4: case CmdMemory6: case CmdMemory8: case CmdMemory12: case CmdMemory16: {
        // Windows keeps 4 GB for itself.
        MEMORYSTATUSEX status{sizeof status};
        const std::uint64_t size = std::uint64_t{kMemorySizesGb[command - CmdMemory4]} << 30;
        return !m_busy && m_system && m_system->package && GlobalMemoryStatusEx(&status) && size + (4ULL << 30) <= status.ullTotalPhys;
    }
    case CmdRegister: return !m_busy && ShowsGooglePlay() && Signature::OfficialFeatures();  // the host does it
    case CmdCheck: return idle;
    case CmdLaunch: return !m_busy && m_system && m_system->package;
    case CmdAndroidSettings: return !m_busy && m_system && m_system->package;
    case CmdStopWsa: return !m_busy && m_system && m_system->package;
    case CmdOpenFolder: { std::error_code ec; return std::filesystem::exists(m_folder, ec); }
    case CmdChangeFolder:
    case CmdSourceMenu:
    case CmdSourceLocal: case CmdSourceMirror: case CmdSourceGitHub: case CmdSourceCustom: return idle;
    case CmdCopyLog: case CmdClearLog: return m_log.Count() > 0;
    case CmdApps: return !m_removing;
    case CmdAppLaunch: case CmdAppUninstall: case CmdAppClear: case CmdAppStore: case CmdAppShortcut: case CmdAppCopy: case CmdAppsRefresh:
        for (const auto& [id, action] : kAppActions)
            if (id == command) return !m_removing && m_apps.Can(action);
        return false;
    default: return true;
    }
}

void MainWindow::UpdateControls() {
    for (UINT id : {CmdInstall, CmdCancel, CmdLaunch, CmdChangeFolder, CmdSourceMenu, CmdBtToggle, CmdRegister, CmdUpdateApp}) {
        HWND b = GetDlgItem(m_hwnd, static_cast<int>(id));
        const bool enable = Can(id);
        if ((IsWindowEnabled(b) != FALSE) != enable) {
            // Never disable the control that has the focus without moving the focus first.
            if (!enable && GetFocus() == b) SendMessageW(m_hwnd, WM_NEXTDLGCTL, 0, FALSE);
            EnableWindow(b, enable);
        }
    }
    if (auto it = m_looks.find(CmdBtToggle); it != m_looks.end()) {
        const std::optional<D2D1_COLOR_F> glow = m_btRunning ? std::optional<D2D1_COLOR_F>(Color::Bluetooth) : std::nullopt;
        if (it->second.glowColor.has_value() != glow.has_value()) {
            it->second.glowColor = glow;
            InvalidateRect(GetDlgItem(m_hwnd, CmdBtToggle), nullptr, FALSE);
        }
    }
}

void MainWindow::SetStatus(Level level, std::wstring text, bool announce) {
    if (announce && (text != m_status || level != m_statusLevel)) Announce(level, text);
    m_statusLevel = level;
    m_status = std::move(text);
    const RECT r{static_cast<LONG>(m_statusRect.left), static_cast<LONG>(m_statusRect.top), static_cast<LONG>(m_statusRect.right),
                 static_cast<LONG>(m_statusRect.bottom)};
    InvalidateRect(m_hwnd, &r, FALSE);
}

void MainWindow::Log(Level level, std::wstring text) {
    m_log.Append(level, std::move(text));
    if (!m_logVisible) {
        ++m_unread;
        m_looks[CmdExpand].badge = m_unread > 99 ? std::wstring(L"99+") : std::to_wstring(m_unread);
        InvalidateRect(GetDlgItem(m_hwnd, CmdExpand), nullptr, FALSE);
    }
}

void MainWindow::SetTaskbar(TBPFLAG state, int permille) {
    if (!m_taskbar) return;
    m_taskbar->SetProgressState(m_hwnd, state);
    if (state == TBPF_NORMAL || state == TBPF_ERROR) m_taskbar->SetProgressValue(m_hwnd, static_cast<ULONGLONG>(std::max(permille, 0)), 1000);
}

void MainWindow::StartAnimation() { SetTimer(m_hwnd, kAnimationTimer, 15, nullptr); }

// Windows' consent for WSA's microphone and camera (install/Privacy.h): Android shows its own
// permission as allowed while Windows blocks the device. Said once while blocked, again after it
// was allowed in between; the host's change notice comes with every change of the consent.
void MainWindow::LogBlockedDevices() {
    static constexpr struct {
        Install::Device device;
        UINT text;
    } kDevices[] = {{Install::Device::Microphone, IDS_LOG_MIC_BLOCKED}, {Install::Device::Camera, IDS_LOG_CAMERA_BLOCKED}};
    for (std::size_t i = 0; i < std::size(kDevices); ++i) {
        const bool blocked = Install::Blocked(Install::DeviceAccess(kDevices[i].device));
        if (blocked && !m_deviceBlocked[i]) Log(Level::Warning, Text::Get(kDevices[i].text));
        m_deviceBlocked[i] = blocked;
    }
}

void MainWindow::UpdateBluetoothRunning() {
    LogBlockedDevices();
    const bool running = Host::Running() && Host::BluetoothEnabled();
    const bool connected = running && Bt::AndroidConnected();
    const Core::Release::State release = Core::Release::HostVerdict();
    // Google Play registration (host/Registration.cpp): registered from this PC, for the ID Android
    // handed over last (none yet: any; a data reset or a new installation gives a new ID, #70), and -
    // after the button started Android - whether the host has the ID now and opened Google's page.
    const std::wstring registeredId = Settings::Read(kGooglePlayRegisteredSetting), currentId = Settings::Read(kGooglePlayIdSetting);
    const bool registered = !registeredId.empty() && (currentId.empty() || currentId == registeredId);
    bool waiting = m_googleWaiting;
    if (waiting && Settings::ReadDword(kGooglePlayIdKnownSetting, 0) != 0) {
        waiting = false;
        SetStatus(Level::Info, Text::Get(IDS_STATUS_REGISTER));
    }
    // Magisk mode changed here: Android takes it at its next start, so once Android confirms it has
    // the new state (the elevation bridge, Host::ConfirmMagisk), it restarts and opens again.
    const std::optional<bool> magiskInAndroid = Host::MagiskInAndroid();
    if (m_magiskRestart && !m_busy && magiskInAndroid && *magiskInAndroid == (Host::ElevationEnabled() && Host::MagiskEnabled())) {
        m_magiskRestart = false;
        m_relaunchAfterStop = true;
        Log(Level::Info, Text::Get(IDS_LOG_MAGISK_RESTART));
        StopWsa();
    }
    if (running == m_btRunning && connected == m_btConnected && release == m_release && registered == m_googleRegistered &&
        waiting == m_googleWaiting)
        return;
    const bool toggled = running != m_btRunning;
    m_btRunning = running;
    m_btConnected = connected;
    m_release = release;
    m_googleRegistered = registered;
    m_googleWaiting = waiting;
    UpdateControls();
    InvalidateRect(GetDlgItem(m_hwnd, CmdBtToggle), nullptr, FALSE);
    if (toggled) ButtonStateChanged(CmdBtToggle);
    m_access.ChildrenChanged();  // the rows of "This PC" (Bluetooth's among them)
    const RECT r{static_cast<LONG>(m_systemCard.left), static_cast<LONG>(m_systemCard.top), static_cast<LONG>(m_systemCard.right),
                 static_cast<LONG>(m_systemCard.bottom)};
    InvalidateRect(m_hwnd, &r, FALSE);
}

}  // namespace WN::Ui
