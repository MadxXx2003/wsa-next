// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: commands - installation, sources, the install folder, language and the help dialogs.
#include "gui/MainWindow.h"
#include "gui/MainWindowDetail.h"
#include "app/Cli.h"
#include "gui/Dialogs.h"
#include "bluetooth/Log.h"
#include "host/Folders.h"
#include "host/Host.h"
#include "host/LastWindow.h"
#include "core/Backup.h"
#include "core/Magisk.h"
#include "core/Uninstall.h"
#include "core/Update.h"
#include "install/Package.h"
#include "install/Setup.h"
#include "install/Traces.h"
#include "keymap/Profile.h"
#include "support/Browser.h"
#include "support/Config.h"
#include "support/HostEvents.h"
#include "support/Settings.h"
#include "support/Text.h"
#include <ShObjIdl.h>
#include <objbase.h>
#include <shellapi.h>
#include <algorithm>
#include <format>
#include <fstream>

#pragma comment(lib, "shell32.lib")

namespace WN::Ui {
using namespace MainWindowDetail;

void MainWindow::OnCommand(UINT id, UINT /*code*/, HWND /*control*/) {
    if (id == IDCANCEL) id = CmdCancel;  // Esc
    if (id == IDOK) return;               // Enter: no default action
    if (id >= CmdLanguageAuto && id <= CmdLanguageLast) {
        SetLanguage(id);
        return;
    }
    if (id >= CmdWindowsFolderFirst && id <= CmdWindowsFolderLast) {
        if (const std::size_t index = id - CmdWindowsFolderFirst; index < m_folderItems.size()) {
            const std::wstring folder = m_folderItems[index];
            if (auto r = Host::RemoveWindowsFolder(folder); !r) Log(Level::Error, r.error());
            else Log(Level::Success, Text::Format(IDS_LOG_WINDOWS_FOLDER_REMOVED, folder));
        }
        return;
    }
    if (!Can(id)) return;
    switch (id) {
    case CmdInstall: StartInstall(); break;
    case CmdUninstall: Uninstall(); break;
    case CmdStopWsa: StopWsa(); break;
    case CmdBtStart: BluetoothStart(); break;
    case CmdBtStop: BluetoothStop(); break;
    case CmdBtToggle:
        if (m_btRunning) BluetoothStop();
        else BluetoothStart();
        break;
    case CmdBtAutostart: BluetoothAutostart(); break;
    case CmdBtLog: BluetoothLog(); break;
    case CmdElevation: ToggleElevation(); break;
    case CmdElevationSu: ToggleElevationSu(); break;
    case CmdElevationMagisk: ToggleMagisk(); break;
    case CmdShareFolders: ToggleShareFolders(); break;
    case CmdInstallApk: PickApk(); break;
    case CmdBackup: BackupData(); break;
    case CmdRestore: RestoreData(); break;
    case CmdDiscardPrevious: DiscardPreviousData(); break;
    case CmdOpenSharedFolder: ShellExecuteW(m_hwnd, L"open", Install::SharedUserFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case CmdDeveloperMode: ToggleDeveloperMode(); break;
    case CmdMemoryDefault: SetVmMemory(0); break;
    case CmdGles31: ToggleGraphics(false); break;
    case CmdVulkanApps: ToggleGraphics(true); break;
    case CmdApps: ToggleApps(); break;
    case CmdAppLaunch: case CmdAppUninstall: case CmdAppClear: case CmdAppStore: case CmdAppShortcut: case CmdAppCopy: case CmdAppsRefresh:
        for (const auto& [command, action] : kAppActions)
            if (command == id) m_apps.Run(action);
        break;
    case CmdThemeAuto: SetTheme(ThemeMode::Automatic); break;
    case CmdThemeLight: SetTheme(ThemeMode::Light); break;
    case CmdThemeDark: SetTheme(ThemeMode::Dark); break;
    case CmdMemory4: case CmdMemory6: case CmdMemory8: case CmdMemory12: case CmdMemory16:
        SetVmMemory(std::uint64_t{kMemorySizesGb[id - CmdMemory4]} << 30);
        break;
    case CmdCopyAdb:
        if (CopyToClipboard(m_hwnd, Install::kAdbAddress)) Log(Level::Success, Text::Format(IDS_LOG_ADB_COPIED, Install::kAdbAddress));
        break;
    case CmdHelloRememberOff: SetHelloRemember(0, IDS_MI_HELLO_REMEMBER_OFF); break;
    case CmdHelloRemember5: SetHelloRemember(5, IDS_MI_HELLO_REMEMBER_5); break;
    case CmdHelloRemember30: SetHelloRemember(30, IDS_MI_HELLO_REMEMBER_30); break;
    case CmdHelloRememberLock: SetHelloRemember(Host::kHelloUntilLocked, IDS_MI_HELLO_REMEMBER_LOCK); break;
    case CmdTray:
        if (auto r = Host::SetTrayEnabled(!Host::TrayEnabled()); !r) Log(Level::Error, r.error());
        InvalidateRect(m_hwnd, nullptr, FALSE);
        break;
    case CmdStopWithLastWindow:
        if (auto r = Host::SetStopWithLastWindow(!Host::StopWithLastWindowEnabled()); !r) Log(Level::Error, r.error());
        break;
    case CmdKeymapper:
        if (auto r = Host::SetKeymapper(!Host::KeymapperEnabled()); !r) Log(Level::Error, r.error());
        break;
    case CmdAndroidDrive:
        if (auto r = Host::SetAndroidDrive(!Host::AndroidDriveEnabled()); !r) Log(Level::Error, r.error());
        break;
    case CmdWindowsDrives: {
        const bool on = !Host::WindowsDrivesEnabled();
        if (auto r = Host::SetWindowsDrives(on); !r) Log(Level::Error, r.error());
        else Log(Level::Success, Text::Get(on ? IDS_LOG_WINDOWS_DRIVES_ON : IDS_LOG_WINDOWS_DRIVES_OFF));
        break;
    }
    case CmdWindowsFolderAdd: AddWindowsFolder(); break;
    case CmdAppsInWindows:
        if (auto r = Host::SetAppsInWindows(!Host::AppsInWindowsEnabled()); !r) Log(Level::Error, r.error());
        break;
    case CmdAppsFolder: EditAppsFolder(); break;
    case CmdKeymapperHelp: Inform(m_hwnd, Text::Get(IDS_KEYMAPPER_HELP_HEADING), Text::Get(IDS_KEYMAPPER_HELP_TEXT)); break;
    case CmdKeymapImport: ImportKeymap(); break;
    case CmdKeymapFolder: {
        std::error_code ec;
        std::filesystem::create_directories(Keymap::ProfileFolder(), ec);
        ShellExecuteW(m_hwnd, L"open", Keymap::ProfileFolder().c_str(), nullptr, nullptr, SW_SHOWNORMAL);
        break;
    }
    case CmdCancel:
        m_worker.request_stop();
        SetStatus(Level::Warning, Text::Get(IDS_STATUS_CANCELING));
        break;
    case CmdCheck: Refresh(); break;
    case CmdLaunch: Launch(); break;
    case CmdRegister: RegisterWithGoogle(); break;
    case CmdAndroidSettings:
        if (auto r = Install::LaunchAndroidSettings(); !r) {
            Log(Level::Error, r.error());
            SetStatus(Level::Error, r.error());
        }
        break;
    case CmdOpenFolder: ShellExecuteW(m_hwnd, L"open", m_folder.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case CmdChangeFolder: ChangeFolder(); break;
    case CmdExit: PostMessageW(m_hwnd, WM_CLOSE, 0, 0); break;
    case CmdSourceMenu: {
        RECT r{};
        GetWindowRect(GetDlgItem(m_hwnd, CmdSourceMenu), &r);
        m_menu.TrackContext(m_hwnd, m_sourceMenu, {r.left, r.bottom + m_fonts.S(2)});
        break;
    }
    case CmdSourceGitHub: SetSource(L"github"); break;
    case CmdSourceMirror: SetSource(L"mirror"); break;
    case CmdSourceLocal: SetSource(L"local"); break;
    case CmdSourceCustom: EditCustomSource(); break;
    case CmdReleases: OpenInBrowser(std::format(L"https://github.com/{}/releases", Config::kGitHubRepo).c_str()); break;
    case CmdSupport: OpenInBrowser(Config::kSupportUrl); break;
    case CmdUpdateApp: UpdateApp(); break;
    case CmdUpdateCheck: Core::Update::SetAutomaticCheck(!Core::Update::AutomaticCheck()); break;
    case CmdViewLog:
    case CmdExpand: SetLogVisible(!m_logVisible, true); break;
    case CmdCopyLog: CopyToClipboard(m_hwnd, m_log.Text()); break;
    case CmdClearLog: m_log.Clear(); UpdateControls(); break;
    case CmdHelpCli: ShowCommandLineHelp(); break;
    case CmdAbout: ShowAbout(); break;
    default: break;
    }
}

// ---------------------------------------------------------------------------
// Installation
// ---------------------------------------------------------------------------
void MainWindow::BeginWork() {
    if (m_worker.joinable()) m_worker.join();
    m_busy = true;
    m_failed = m_finished = false;
    m_progress = {};
    m_shown = 0;
    m_spokenPhase.clear();
    m_spokenTenth = m_spokenPercent = -1;
    m_animStart = GetTickCount64();
    UpdateControls();
    SetTaskbar(TBPF_INDETERMINATE);
    StartAnimation();
}

void MainWindow::StartInstall() {
    if (!m_manifest) return;
    // The source offers an older release: going back happens only when the person confirms it.
    const bool older = !m_state.components.empty() && m_plan.older;
    if (older && !Confirm(m_hwnd, Text::Get(IDS_ROLLBACK_HEADING), Text::Format(IDS_ROLLBACK_TEXT, m_state.version, m_manifest->version),
                          Text::Get(IDS_ROLLBACK_OK), true))
        return;
    m_removing = false;
    BeginWork();

    HWND hwnd = m_hwnd;
    Core::Options options;
    options.folder = m_folder;
    options.allowOlder = older;
    m_worker = std::jthread([hwnd, manifest = *m_manifest, options](std::stop_token stop) {
        // The package manager's asynchronous operations block: a multithreaded apartment.
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Core::Callbacks cb;
        cb.log = [hwnd](Level level, std::wstring text) {
            PostOwned(hwnd, WM_APP_LOG, std::make_unique<LogMessage>(LogMessage{level, std::move(text)}));
        };
        cb.progress = [hwnd](const Core::Progress& p) { PostOwned(hwnd, WM_APP_PROGRESS, std::make_unique<Core::Progress>(p)); };
        cb.confirm = [hwnd](const std::wstring& question) {
            // Synchronous: the worker waits for the answer. Fails (no) when the window is gone.
            return SendMessageW(hwnd, WM_APP_CONFIRM, 0, reinterpret_cast<LPARAM>(&question)) == 1;
        };
        auto result = Core::Run(manifest, options, cb, stop);
        auto done = std::make_unique<DoneMessage>();
        done->ok = result.has_value();
        done->canceled = stop.stop_requested();
        done->restart = result && result->restartNeeded;
        if (!result) done->error = result.error();
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

// WSA-Next's own update: WSA-Next Setup of the newer version, downloaded and checked here, then
// Windows Installer replaces this program and opens it again. Without Setup (WSA-Next.zip) the
// release page opens instead.
void MainWindow::UpdateApp() {
    const Core::AppRelease* app = m_manifest ? Core::Update::NewerApp(*m_manifest) : nullptr;
    if (!app) return;
    if (!Install::SetupProduct()) {
        OpenInBrowser(std::format(L"https://github.com/{}/releases/latest", Config::kGitHubRepo).c_str());
        return;
    }
    m_removing = false;
    BeginWork();
    const std::wstring phase = Text::Format(IDS_LOG_APP_DOWNLOAD, app->version, FormatBytes(app->size));
    Log(Level::Info, phase);
    HWND hwnd = m_hwnd;
    m_worker = std::jthread([hwnd, release = *app, phase](std::stop_token stop) {
        const auto progress = [hwnd, &phase](std::uint64_t done, std::uint64_t total) {
            auto p = std::make_unique<Core::Progress>();
            p->phase = phase;
            p->done = done;
            p->total = total;
            p->permille = total ? static_cast<int>(done * 1000 / total) : -1;
            PostOwned(hwnd, WM_APP_PROGRESS, std::move(p));
        };
        const auto log = [hwnd](std::wstring text) { PostOwned(hwnd, WM_APP_LOG, std::make_unique<LogMessage>(LogMessage{Level::Info, std::move(text)})); };
        auto result = Core::Update::DownloadAndStartSetup(release, progress, log, stop);
        auto done = std::make_unique<DoneMessage>();
        done->setup = true;
        done->ok = result.has_value();
        done->canceled = stop.stop_requested();
        if (!result) done->error = result.error();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

void MainWindow::OnSetupDone(bool ok, bool canceled, const std::wstring& error) {
    if (!ok) {
        OnInstallDone(false, canceled, false, error);
        return;
    }
    m_busy = false;
    const std::wstring text = Text::Format(IDS_STATUS_APP_SETUP, m_appUpdate);
    Log(Level::Info, text);
    SetStatus(Level::Info, text);
    // Windows Installer replaces WSA-Next.exe: this window closes now and opens again after it.
    PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
}

void MainWindow::OnInstallDone(bool ok, bool canceled, bool restart, const std::wstring& error) {
    m_busy = false;
    m_failed = !ok && !canceled;
    m_finished = ok;
    m_progress.permille = ok ? 1000 : m_progress.permille;
    StartAnimation();
    SetTaskbar(ok ? TBPF_NOPROGRESS : canceled ? TBPF_NOPROGRESS : TBPF_ERROR, 1000);
    m_state = Core::ReadState(m_folder);
    // The outcome stays in the status line while the window reads the new state.
    const Level level = ok ? Level::Success : canceled ? Level::Warning : Level::Error;
    const std::wstring text = ok         ? Text::Format(restart ? IDS_STATUS_RESTART : IDS_STATUS_DONE, m_manifest ? m_manifest->version : L"")
                              : canceled ? Text::Get(IDS_STATUS_CANCELED)
                                         : Text::Format(IDS_STATUS_FAILED, error);
    Log(level, text);
    SetStatus(level, text);
    if (ok) {
        FLASHWINFO flash{sizeof flash, m_hwnd, FLASHW_TRAY | FLASHW_TIMERNOFG, 0, 0};
        FlashWindowEx(&flash);
        if (restart) {
            const bool now = Confirm(m_hwnd, Text::Get(IDS_RESTART_HEADING), text, Text::Get(IDS_RESTART_OK));
            if (now) ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
        }
    }
    Refresh(true);  // the package and the components changed
    SetStatus(level, text);
}

// ---------------------------------------------------------------------------
// Uninstallation: keep the Android data, or remove everything (asked twice)
// ---------------------------------------------------------------------------
void MainWindow::Uninstall() {
    const std::filesystem::path data = Install::PackageDataFolder();
    const std::wstring dataSize = FormatBytes(Install::FolderSize(data));
    DialogSpec spec;
    spec.heading = Text::Get(IDS_UNINSTALL_HEADING);
    spec.message = Text::Format(IDS_UNINSTALL_MESSAGE, m_folder.wstring(), dataSize);
    spec.ok = Text::Get(IDS_UNINSTALL_KEEP);
    spec.extra = Text::Get(IDS_UNINSTALL_ALL);
    spec.width = 560;
    const int choice = RunDialog(m_hwnd, spec).button;
    const bool everything = choice == 2;
    const bool go = choice == 1 || (everything && Confirm(m_hwnd, Text::Get(IDS_UNINSTALL_ALL_HEADING),
                                                          Text::Format(IDS_UNINSTALL_ALL_MESSAGE, dataSize),
                                                          Text::Get(IDS_UNINSTALL_ALL_OK), true));
    if (!go) return;

    // Installed with WSA-Next Setup: Windows Installer removes WSA-Next (with its own progress bar)
    // and this window closes, so that WSA-Next.exe is not in use.
    if (const auto product = Install::SetupProduct()) {
        if (auto r = Install::RemoveThroughSetup(*product, everything, false); !r) {
            Log(Level::Error, r.error());
            SetStatus(Level::Error, r.error());
            return;
        }
        PostMessageW(m_hwnd, WM_CLOSE, 0, 0);
        return;
    }

    m_removing = true;
    BeginWork();
    HWND hwnd = m_hwnd;
    m_worker = std::jthread([hwnd, folder = m_folder, everything](std::stop_token) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        Core::Callbacks cb;
        cb.log = [hwnd](Level level, std::wstring text) {
            PostOwned(hwnd, WM_APP_LOG, std::make_unique<LogMessage>(LogMessage{level, std::move(text)}));
        };
        cb.progress = [hwnd](const Core::Progress& p) { PostOwned(hwnd, WM_APP_PROGRESS, std::make_unique<Core::Progress>(p)); };
        cb.confirm = [](const std::wstring&) { return true; };  // asked before the start
        auto result = Core::Uninstall(folder, everything ? Core::Removal::Everything : Core::Removal::KeepData, cb);
        auto done = std::make_unique<DoneMessage>();
        done->removal = true;
        done->everything = everything;
        done->ok = result.has_value();
        if (result) {
            done->restart = result->restartNeeded;
            done->leftovers = result->leftovers.size();
        } else {
            done->error = result.error();
        }
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

void MainWindow::StopWsa() {
    BeginWork();
    SetStatus(Level::Info, Text::Get(IDS_STATUS_WSA_STOPPING));
    HWND hwnd = m_hwnd;
    m_worker = std::jthread([hwnd](std::stop_token) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto done = std::make_unique<DoneMessage>();
        done->stop = Install::Stop();
        done->ok = *done->stop != Guest::VmStop::Failed;
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

void MainWindow::OnStopDone(Guest::VmStop result) {
    m_busy = false;
    m_failed = result == Guest::VmStop::Failed;
    m_finished = !m_failed;
    m_progress.permille = 1000;
    StartAnimation();
    SetTaskbar(m_failed ? TBPF_ERROR : TBPF_NOPROGRESS, 1000);
    const UINT id = result == Guest::VmStop::ShutDown     ? IDS_STATUS_WSA_STOPPED
                    : result == Guest::VmStop::Terminated ? IDS_STATUS_WSA_TERMINATED
                    : result == Guest::VmStop::NotRunning ? IDS_STATUS_WSA_NOT_RUNNING
                                                          : IDS_STATUS_WSA_STOP_FAILED;
    const Level level = result == Guest::VmStop::Failed ? Level::Error : result == Guest::VmStop::Terminated ? Level::Warning : Level::Success;
    Log(level, Text::Get(id));
    SetStatus(level, Text::Get(id));
    UpdateControls();
    // A settings change requested a restart. The guest may already have stopped on its own.
    if (std::exchange(m_launchAfterStop, false) && result != Guest::VmStop::Failed) {
        m_relaunchAfterStop = false;
        Launch();
        return;
    }
    if (std::exchange(m_relaunchAfterStop, false) && result != Guest::VmStop::Failed) {
        if (auto r = Install::LaunchAndroidSettings(); !r) {
            Log(Level::Error, r.error());
            SetStatus(Level::Error, r.error());
        }
    }
}

void MainWindow::OnUninstallDone(bool ok, bool everything, bool restart, std::size_t leftovers, const std::wstring& error) {
    m_busy = m_removing = false;
    const bool clean = ok && leftovers == 0;
    m_failed = !clean;
    m_finished = clean;
    m_progress.permille = 1000;
    StartAnimation();
    SetTaskbar(clean ? TBPF_NOPROGRESS : TBPF_ERROR, 1000);
    if (ok && everything) m_forgetSettings = true;
    m_state = Core::ReadState(m_folder);
    const std::wstring text = !ok        ? Text::Format(IDS_STATUS_REMOVE_FAILED, error)
                              : everything ? Text::Get(IDS_STATUS_REMOVED_ALL)
                                           : Text::Get(IDS_STATUS_REMOVED);
    const Level level = !ok ? Level::Error : leftovers ? Level::Warning : Level::Success;
    Log(level, text);
    Refresh(true);  // the package and the folder are gone; the release can be installed again
    SetStatus(level, text);
    if (ok && restart) {
        const bool now = Confirm(m_hwnd, Text::Get(IDS_RESTART_HEADING), Text::Get(IDS_LOG_VMP_OFF), Text::Get(IDS_RESTART_OK));
        if (now) ShellExecuteW(nullptr, L"open", L"shutdown.exe", L"/r /t 0", nullptr, SW_HIDE);
    }
}

// ---------------------------------------------------------------------------
// Bluetooth for Android: a bridge of the background host (src/host), which keeps working after
// this window is closed; "Start with Windows" adds the host's logon task.
// ---------------------------------------------------------------------------
void MainWindow::BluetoothStart() {
    if (auto r = Host::SetBluetoothEnabled(true); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    Log(Level::Success, Text::Get(IDS_LOG_BT_STARTED));
    SetStatus(Level::Success, Text::Get(IDS_LOG_BT_STARTED));
    UpdateBluetoothRunning();
}

void MainWindow::BluetoothStop() {
    if (auto r = Host::SetBluetoothEnabled(false); !r) Log(Level::Warning, r.error());
    Log(Level::Info, Text::Get(IDS_LOG_BT_STOPPED));
    SetStatus(Level::Info, Text::Get(IDS_LOG_BT_STOPPED));
    UpdateBluetoothRunning();
}

void MainWindow::BluetoothAutostart() {
    const bool enable = !m_btAutostart;
    if (auto r = Host::SetAutostart(enable); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    m_btAutostart = enable;
    Log(Level::Success, enable ? Text::Format(IDS_LOG_BT_AUTOSTART_ON, Host::kAutostartTask) : Text::Get(IDS_LOG_BT_AUTOSTART_OFF));
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

// Root for Android apps: turning it on asks first (what it means is said once, plainly).
void MainWindow::ToggleElevation() {
    const bool enable = !Host::ElevationEnabled();
    if (enable && !Confirm(m_hwnd, Text::Get(IDS_ELEVATION_HEADING), Text::Get(IDS_ELEVATION_TEXT), Text::Get(IDS_ELEVATION_OK), true)) return;
    if (auto r = Host::SetElevationEnabled(enable); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    Log(Level::Success, Text::Get(enable ? IDS_LOG_ELEVATION_ON : IDS_LOG_ELEVATION_OFF));
    m_magiskRestart = Host::MagiskEnabled();  // Magisk mode follows root: Android restarts with or without it
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

// "su for root apps": root apps look for su; while on, Android offers it (a link to 0).
void MainWindow::ToggleElevationSu() {
    const bool enable = !Host::ElevationSuEnabled();
    if (auto r = Host::SetElevationSuEnabled(enable); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    Log(Level::Success, Text::Get(enable ? IDS_LOG_ELEVATION_SU_ON : IDS_LOG_ELEVATION_SU_OFF));
    InvalidateRect(m_hwnd, nullptr, FALSE);
}

// Magisk mode: the official Magisk from topjohnwu's GitHub releases (downloaded now, checked
// against the SHA-256 GitHub lists) - su for the apps granted in Magisk, Zygisk, modules. Android
// takes it at its next start, so once Android confirms it has Magisk (or has dropped it), Android
// restarts on its own.
void MainWindow::ToggleMagisk() {
    if (Host::MagiskEnabled()) {
        if (auto r = Host::SetMagiskEnabled(false); !r) {
            Log(Level::Error, r.error());
            SetStatus(Level::Error, r.error());
            return;
        }
        Log(Level::Success, Text::Get(IDS_LOG_MAGISK_OFF));
        SetStatus(Level::Info, Text::Get(IDS_LOG_MAGISK_OFF));
        m_magiskRestart = true;
        UpdateBluetoothRunning();  // Android may have confirmed already
        return;
    }
    if (!Confirm(m_hwnd, Text::Get(IDS_MAGISK_HEADING), Text::Get(IDS_MAGISK_TEXT), Text::Get(IDS_MAGISK_OK), true)) return;
    m_removing = false;
    BeginWork();
    HWND hwnd = m_hwnd;
    m_worker = std::jthread([hwnd](std::stop_token stop) {
        auto done = std::make_unique<DoneMessage>();
        done->magisk = true;
        auto release = Core::Magisk::Latest(stop);
        if (release) {
            done->magiskVersion = release->version;
            const std::wstring phase = Text::Format(IDS_LOG_MAGISK_DOWNLOAD, release->version, FormatBytes(release->size));
            const auto stored = Core::Magisk::Verified();
            if (!stored || stored->sha256 != release->sha256)  // otherwise Download keeps the checked copy
                PostOwned(hwnd, WM_APP_LOG, std::make_unique<LogMessage>(LogMessage{Level::Info, phase}));
            const auto progress = [hwnd, &phase](std::uint64_t got, std::uint64_t total) {
                auto p = std::make_unique<Core::Progress>();
                p->phase = phase;
                p->done = got;
                p->total = total;
                p->permille = total ? static_cast<int>(got * 1000 / total) : -1;
                PostOwned(hwnd, WM_APP_PROGRESS, std::move(p));
            };
            const auto log = [hwnd](std::wstring text) { PostOwned(hwnd, WM_APP_LOG, std::make_unique<LogMessage>(LogMessage{Level::Info, std::move(text)})); };
            auto r = Core::Magisk::Download(*release, progress, log, stop);
            done->ok = r.has_value();
            if (!r) done->error = r.error();
        } else {
            done->error = release.error();
        }
        done->canceled = stop.stop_requested();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

void MainWindow::OnMagiskDone(bool ok, bool canceled, const std::wstring& error, const std::wstring& version) {
    m_busy = false;
    m_failed = !ok && !canceled;
    m_finished = ok;
    StartAnimation();
    SetTaskbar(m_failed ? TBPF_ERROR : TBPF_NOPROGRESS, 1000);
    if (!ok) {  // Magisk mode stays off
        const Level level = canceled ? Level::Warning : Level::Error;
        const std::wstring text = canceled ? Text::Get(IDS_CANCELED) : error;
        Log(level, text);
        SetStatus(level, text);
        UpdateControls();
        return;
    }
    if (auto r = Host::SetMagiskEnabled(true); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    const std::wstring text = Text::Format(IDS_LOG_MAGISK_ON, version);
    Log(Level::Success, text);
    SetStatus(Level::Success, text);
    m_magiskRestart = true;
    UpdateControls();
}

// WSA's "Share user folders" (an experimental WSA option, off by default): Windows shares a folder
// with Android, shown as /sdcard/Windows. Turning it on asks first, because every Android app
// allowed into storage can then read and change those files. WSA reads it when the VM starts, so
// a running Android restarts and opens again.
void MainWindow::ToggleShareFolders() {
    const bool enable = !Install::UserFolderSharing();
    if (enable && !Confirm(m_hwnd, Text::Get(IDS_SHARE_FOLDERS_HEADING), Text::Format(IDS_SHARE_FOLDERS_TEXT, Install::SharedUserFolder().wstring()),
                           Text::Get(IDS_SHARE_FOLDERS_OK), true))
        return;
    if (auto r = Install::SetUserFolderSharing(enable); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    const std::wstring text = Text::Get(enable ? IDS_LOG_SHARE_FOLDERS_ON : IDS_LOG_SHARE_FOLDERS_OFF);
    Log(Level::Success, text);
    SetStatus(Level::Success, text);
    if (!m_busy && Guest::FindWsaVm()) {
        m_relaunchAfterStop = true;
        StopWsa();
    }
}

// WSA's developer mode (adb at 127.0.0.1:58526), switched without restarting Android (#7): WSA's
// own setting, applied to a running Android at once, and adb relayed by the background host from
// this PC only. WSA Settings' switch works side by side on the same setting. The menu's check
// mark shows it.
void MainWindow::ToggleDeveloperMode() {
    const bool enable = !Install::DeveloperMode();
    if (auto r = Host::SetDeveloperMode(enable); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    const std::wstring text = enable ? Text::Format(IDS_LOG_DEV_MODE_ON, Install::kAdbAddress) : Text::Get(IDS_LOG_DEV_MODE_OFF);
    Log(Level::Success, text);
    SetStatus(Level::Success, text);
}

// The memory of WSA's VM (WSA's own setting, as in WSA Settings > System), from Android's next start:
// a running Android restarts.
void MainWindow::SetVmMemory(std::uint64_t bytes) {
    if (bytes == Install::VmMemory()) return;
    if (auto r = Install::SetVmMemory(bytes); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    const std::wstring text = bytes ? Text::Format(IDS_LOG_MEMORY, FormatBytes(bytes)) : Text::Get(IDS_LOG_MEMORY_DEFAULT);
    Log(Level::Success, text);
    SetStatus(Level::Success, text);
    if (!m_busy && Guest::FindWsaVm()) {
        m_relaunchAfterStop = true;
        StopWsa();
    }
}

// OpenGL ES 3.1 (Install::Gles31) or Vulkan for Android apps (Install::VulkanForApps), both
// experimental: read when Android starts, so a running Android restarts and opens again.
void MainWindow::ToggleGraphics(bool vulkanForApps) {
    const bool enable = !(vulkanForApps ? Install::VulkanForApps() : Install::Gles31());
    if (auto r = vulkanForApps ? Install::SetVulkanForApps(enable) : Install::SetGles31(enable); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    const std::wstring text = Text::Get(vulkanForApps ? (enable ? IDS_LOG_VULKAN_APPS_ON : IDS_LOG_VULKAN_APPS_OFF)
                                                      : (enable ? IDS_LOG_GLES31_ON : IDS_LOG_GLES31_OFF));
    Log(Level::Success, text);
    SetStatus(Level::Success, text);
    if (!m_busy && Guest::FindWsaVm()) {
        m_relaunchAfterStop = true;
        StopWsa();
    }
}

// Android apps: each file in a "WSA-Next.exe open-apk" process of its own (the dialog of a double
// click), so that this window stays free while it installs.
void MainWindow::OpenApk(const std::wstring& file) {
    const std::wstring self = ModulePath();
    std::wstring command = std::format(L"\"{}\" open-apk \"{}\"", self, file);
    STARTUPINFOW si{sizeof si};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(self.c_str(), command.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        Log(Level::Error, ErrorText(Text::Format(IDS_APK_CTX_READ, std::filesystem::path(file).filename().wstring()), GetLastError()));
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
}

void MainWindow::PickApk() {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf())))) return;
    const std::wstring name = Text::Get(IDS_APK_FILTER);
    const COMDLG_FILTERSPEC filter[] = {{name.c_str(), L"*.apk;*.apks;*.apkm;*.xapk"}};
    dialog->SetFileTypes(1, filter);
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM | FOS_ALLOWMULTISELECT);
    dialog->SetTitle(Text::Get(IDS_APK_TITLE).c_str());
    if (FAILED(dialog->Show(m_hwnd))) return;
    ComPtr<IShellItemArray> items;
    DWORD count = 0;
    if (FAILED(dialog->GetResults(items.GetAddressOf())) || FAILED(items->GetCount(&count))) return;
    for (DWORD i = 0; i < count; ++i) {
        ComPtr<IShellItem> item;
        PWSTR path = nullptr;
        if (FAILED(items->GetItemAt(i, item.GetAddressOf())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) continue;
        OpenApk(path);
        CoTaskMemFree(path);
    }
}

// A key map from someone else (or a backup): checked like the host reads it, then saved under
// its game's package, where the host takes it the next time the game comes to the front.
void MainWindow::ImportKeymap() {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf())))) return;
    const std::wstring name = Text::Get(IDS_KEYMAP_FILTER);
    const COMDLG_FILTERSPEC filter[] = {{name.c_str(), L"*.json"}};
    dialog->SetFileTypes(1, filter);
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_FILEMUSTEXIST | FOS_FORCEFILESYSTEM);
    dialog->SetTitle(Text::Get(IDS_KEYMAP_IMPORT_TITLE).c_str());
    if (FAILED(dialog->Show(m_hwnd))) return;
    ComPtr<IShellItem> item;
    PWSTR picked = nullptr;
    if (FAILED(dialog->GetResult(item.GetAddressOf())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &picked))) return;
    const std::filesystem::path file = picked;
    CoTaskMemFree(picked);

    std::ifstream in(file, std::ios::binary);
    std::string text;
    text.resize(256 * 1024);  // a key map is a few kilobytes
    in.read(text.data(), static_cast<std::streamsize>(text.size()));
    text.resize(static_cast<std::size_t>(in.gcount()));
    auto profile = Keymap::ParseProfile(text);
    if (!profile) {
        Log(Level::Error, Text::Format(IDS_LOG_KEYMAP_BAD, file.filename().wstring(), profile.error()));
        return;
    }
    if (Keymap::LoadProfile(profile->package) &&
        !Confirm(m_hwnd, Text::Get(IDS_KEYMAP_REPLACE_HEADING), Text::Format(IDS_KEYMAP_REPLACE_TEXT, profile->package),
                 Text::Get(IDS_KEYMAP_REPLACE_OK)))
        return;
    if (auto r = Keymap::SaveProfile(*profile); !r) Log(Level::Error, r.error());
    else Log(Level::Success, Text::Format(IDS_LOG_KEYMAP_IMPORTED, profile->package));
}

namespace {

std::optional<std::filesystem::path> PickFolder(HWND owner, const std::wstring& title) {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf())))) return std::nullopt;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(title.c_str());
    if (FAILED(dialog->Show(owner))) return std::nullopt;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(item.GetAddressOf())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return std::nullopt;
    std::filesystem::path chosen = path;
    CoTaskMemFree(path);
    return chosen;
}

}  // namespace

// A Windows folder for Android: the background host shares it at /sdcard/PC/<its name> while WSA runs.
void MainWindow::AddWindowsFolder() {
    const auto folder = PickFolder(m_hwnd, Text::Get(IDS_WINDOWS_FOLDER_PICK));
    if (!folder) return;
    if (auto r = Host::AddWindowsFolder(folder->wstring()); !r) {
        Log(Level::Error, r.error());
        return;
    }
    std::wstring where = L"/sdcard/PC";
    for (const Host::WindowsShare& share : Host::WindowsShares())
        if (_wcsicmp(share.path.c_str(), folder->c_str()) == 0) where += L"/" + share.name;
    Log(Level::Success, Text::Format(IDS_LOG_WINDOWS_FOLDER_ADDED, folder->wstring(), where));
}

// Android's data (core/Backup.h): WSA stops, its disks are copied with the progress bar.
void MainWindow::BackupData() {
    const auto parent = PickFolder(m_hwnd, Text::Get(IDS_BACKUP_PICK));
    if (!parent) return;
    BeginWork();
    Log(Level::Info, Text::Get(IDS_LOG_BACKUP_START));
    HWND hwnd = m_hwnd;
    m_worker = std::jthread([hwnd, parent = *parent, release = m_state.version](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto result = Core::Backup::Save(
            parent, release, [hwnd](const Core::Progress& p) { PostOwned(hwnd, WM_APP_PROGRESS, std::make_unique<Core::Progress>(p)); }, stop);
        auto done = std::make_unique<DoneMessage>();
        done->backup = true;
        done->ok = result.has_value();
        done->canceled = stop.stop_requested();
        if (result) done->backupFolder = *result;
        else done->error = result.error();
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

void MainWindow::RestoreData() {
    const auto folder = PickFolder(m_hwnd, Text::Get(IDS_RESTORE_PICK));
    if (!folder) return;
    const auto info = Core::Backup::Read(*folder);
    if (!info) {
        const std::wstring text = Text::Format(IDS_BACKUP_NOT_ONE, folder->wstring());
        Log(Level::Error, text);
        SetStatus(Level::Error, text);
        return;
    }
    const std::wstring previous = (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring();
    if (!Confirm(m_hwnd, Text::Get(IDS_RESTORE_HEADING),
                 Text::Format(IDS_RESTORE_TEXT, info->created, info->release.empty() ? Text::Get(IDS_UNKNOWN) : info->release, FormatBytes(info->bytes), previous),
                 Text::Get(IDS_RESTORE_OK), true))
        return;
    BeginWork();
    HWND hwnd = m_hwnd;
    m_worker = std::jthread([hwnd, folder = *folder](std::stop_token stop) {
        const HRESULT com = CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto result = Core::Backup::Restore(
            folder, [hwnd](const Core::Progress& p) { PostOwned(hwnd, WM_APP_PROGRESS, std::make_unique<Core::Progress>(p)); }, stop);
        auto done = std::make_unique<DoneMessage>();
        done->restore = true;
        done->ok = result.has_value();
        done->canceled = stop.stop_requested();
        done->backupFolder = folder;
        if (!result) done->error = result.error();
        if (SUCCEEDED(com)) CoUninitialize();
        PostOwned(hwnd, WM_APP_DONE, std::move(done));
    });
}

// The safety net a restoration left (the data it replaced), deleted after a question.
void MainWindow::DiscardPreviousData() {
    const std::uint64_t bytes = Core::Backup::PreviousBytes();
    if (bytes == 0) return;
    const std::wstring folder = (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring();
    if (!Confirm(m_hwnd, Text::Get(IDS_DISCARD_HEADING), Text::Format(IDS_DISCARD_TEXT, FormatBytes(bytes), folder), Text::Get(IDS_DISCARD_OK), true))
        return;
    if (auto r = Core::Backup::DiscardPrevious(); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        return;
    }
    const std::wstring text = Text::Format(IDS_LOG_DISCARDED, FormatBytes(bytes));
    Log(Level::Success, text);
    SetStatus(Level::Success, text);
    UpdateControls();
}

void MainWindow::OnBackupDone(bool ok, bool canceled, bool restore, const std::filesystem::path& folder, const std::wstring& error) {
    m_busy = false;
    m_failed = !ok && !canceled;
    m_finished = ok;
    m_progress.permille = 1000;
    StartAnimation();
    SetTaskbar(m_failed ? TBPF_ERROR : TBPF_NOPROGRESS, 1000);
    Level level = Level::Success;
    std::wstring text;
    if (!ok) {
        level = canceled ? Level::Warning : Level::Error;
        text = canceled ? Text::Get(IDS_CANCELED) : error;
    } else if (restore) {
        text = Text::Format(IDS_LOG_RESTORE_DONE, (Core::Backup::DataFolder() / Core::Backup::kPreviousFolder).wstring());
    } else {
        std::uint64_t bytes = 0;
        if (const auto info = Core::Backup::Read(folder)) bytes = info->bytes;
        text = Text::Format(IDS_LOG_BACKUP_DONE, folder.wstring(), FormatBytes(bytes));
    }
    Log(level, text);
    SetStatus(level, text);
    UpdateControls();
}

void MainWindow::DroppedFiles(HDROP drop) {
    const UINT count = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
    for (UINT i = 0; i < count; ++i) {
        const UINT length = DragQueryFileW(drop, i, nullptr, 0);
        std::wstring path(length, L'\0');
        if (DragQueryFileW(drop, i, path.data(), length + 1) == length) OpenApk(path);
    }
    DragFinish(drop);
}

// Remember Windows Hello for Android apps: off by default; turning it on asks first, because
// whoever uses the unlocked PC meanwhile gets into those apps too. Read by the host per request.
void MainWindow::SetHelloRemember(std::uint32_t minutes, UINT choice) {
    if (minutes != 0 && Host::HelloRememberMinutes() == 0 &&
        !Confirm(m_hwnd, Text::Get(IDS_HELLO_REMEMBER_HEADING), Text::Get(IDS_HELLO_REMEMBER_TEXT), Text::Get(IDS_HELLO_REMEMBER_OK), true))
        return;
    Host::SetHelloRememberMinutes(minutes);
    Log(Level::Success, Text::Get(IDS_MI_HELLO_REMEMBER) + L": " + Text::Get(choice));
}

void MainWindow::BluetoothLog() {
    const std::filesystem::path log = Bt::LogFolder() / L"bluetooth.log";
    ShellExecuteW(m_hwnd, L"open", log.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

namespace {

HWND g_launchWatcher = nullptr;  // the window watching a Launch (EVENT_OBJECT_SHOW callbacks come on its thread)

void CALLBACK OnWindowShown(HWINEVENTHOOK, DWORD, HWND window, LONG object, LONG child, DWORD, DWORD) {
    if (object == OBJID_WINDOW && child == CHILDID_SELF && g_launchWatcher && Host::AndroidWindow(window))
        PostMessageW(g_launchWatcher, WM_APP_ANDROID_SHOWN, 0, 0);
}

bool AnyAndroidWindow() {
    bool found = false;
    EnumWindows(
        [](HWND window, LPARAM result) -> BOOL {
            if (!Host::AndroidWindow(window)) return TRUE;
            *reinterpret_cast<bool*>(result) = true;
            return FALSE;
        },
        reinterpret_cast<LPARAM>(&found));
    return found;
}

}  // namespace

void MainWindow::Launch() {
    Log(Level::Info, Text::Get(IDS_LOG_LAUNCH));
    // WSA running with no Android window: Android sleeps, and Microsoft's side wakes it for the app.
    const bool asleep = Guest::FindWsaVm().has_value() && !AnyAndroidWindow();
    if (auto r = Install::LaunchAndroid(); !r) {
        Log(Level::Error, r.error());
        SetStatus(Level::Error, r.error());
        if (Install::VirtualizationOffInFirmware()) Inform(m_hwnd, Text::Get(IDS_VIRT_OFF_TITLE), r.error());
        return;
    }
    if (asleep) WatchLaunch();
}

// A woken Android shows the app within a second or two. Once (2026-12-06, an Android that had slept
// for half an hour) it stayed asleep with the app started inside, and nothing showed until WSA was
// restarted. Success is the window's own appearance (a WinEvent); only its absence needs the clock:
// one timer, after which the user is asked, as a slow PC (Android's memory paged out after a long
// idle) may only need more time.
void MainWindow::WatchLaunch() {
    EndLaunchWatch();
    g_launchWatcher = m_hwnd;
    m_launchWatch = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, OnWindowShown, 0, 0,
                                    WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    if (m_launchWatch) SetTimer(m_hwnd, kLaunchTimer, kLaunchWaitMs, nullptr);
}

void MainWindow::EndLaunchWatch() {
    KillTimer(m_hwnd, kLaunchTimer);
    if (m_launchWatch) UnhookWinEvent(m_launchWatch);
    m_launchWatch = nullptr;
    g_launchWatcher = nullptr;
}

void MainWindow::OnLaunchSilent() {
    EndLaunchWatch();
    if (AnyAndroidWindow() || m_busy || !Guest::FindWsaVm()) return;  // it came after all, or another job runs
    Log(Level::Warning, Text::Get(IDS_LOG_LAUNCH_SILENT));
    if (!Confirm(m_hwnd, Text::Get(IDS_LAUNCH_SILENT_TITLE), Text::Get(IDS_LAUNCH_SILENT), Text::Get(IDS_LAUNCH_RESTART))) return;
    if (AnyAndroidWindow() || m_busy) return;  // it came while the question was open
    m_launchAfterStop = true;
    StopWsa();
}

// Google Play registration: the background host knows the device ID (Android hands it over at every
// start) and does the work - the ID to the clipboard, Google's page in the browser. Without the ID yet,
// Android is started and the host finishes the job when the ID arrives.
void MainWindow::RegisterWithGoogle() {
    if (!RequestHostRegistration()) {
        Log(Level::Error, Text::Get(IDS_STATUS_REGISTER_NOHOST));
        SetStatus(Level::Error, Text::Get(IDS_STATUS_REGISTER_NOHOST));
        return;
    }
    if (Settings::ReadDword(kGooglePlayIdKnownSetting, 0) != 0) {
        Log(Level::Info, Text::Get(IDS_STATUS_REGISTER));
        SetStatus(Level::Info, Text::Get(IDS_STATUS_REGISTER));
        return;
    }
    if (Install::VirtualizationOffInFirmware()) {  // Android cannot start to hand the ID over: Launch says why
        Launch();
        return;
    }
    m_googleWaiting = true;
    Log(Level::Info, Text::Get(IDS_STATUS_REGISTER_WAIT));
    SetStatus(Level::Info, Text::Get(IDS_STATUS_REGISTER_WAIT));
    const RECT r{static_cast<LONG>(m_systemCard.left), static_cast<LONG>(m_systemCard.top), static_cast<LONG>(m_systemCard.right),
                 static_cast<LONG>(m_systemCard.bottom)};
    InvalidateRect(m_hwnd, &r, FALSE);
    Launch();
}

// ---------------------------------------------------------------------------
// Source and folder
// ---------------------------------------------------------------------------
void MainWindow::SetSource(const std::wstring& key) {
    Settings::Write(L"Source", key);
    SetWindowTextW(GetDlgItem(m_hwnd, CmdSourceMenu), SourceSummary().c_str());
    InvalidateRect(GetDlgItem(m_hwnd, CmdSourceMenu), nullptr, FALSE);
    Log(Level::Info, Text::Format(IDS_LOG_SOURCE, SourceSummary()));
    Refresh();
}

void MainWindow::EditCustomSource() {
    DialogSpec spec;
    spec.heading = Text::Get(IDS_CUSTOM_HEADING);
    spec.message = Text::Get(IDS_CUSTOM_MESSAGE);
    spec.fields = {{Text::Get(IDS_CUSTOM_FIELD), Settings::Read(L"CustomManifest"), L"https://example.org/wsa-next/manifest.json"}};
    spec.width = 560;
    spec.validate = [](const std::vector<std::wstring>& v) -> std::optional<std::wstring> {
        const std::wstring& url = v[0];
        if (url.starts_with(L"https://") || url.starts_with(L"http://localhost/") || url.starts_with(L"http://127.0.0.1/"))
            return std::nullopt;
        return Text::Get(IDS_CUSTOM_INVALID);
    };
    const auto result = RunDialog(m_hwnd, spec);
    if (result.button != 1) return;
    Settings::Write(L"CustomManifest", result.values[0]);
    SetSource(L"custom");
}

// Android > Start menu folder for Android apps (#53): a name, or "No folder" when there is one.
void MainWindow::EditAppsFolder() {
    const std::wstring current = Host::AppsFolder();
    const auto trimmed = [](std::wstring name) {
        name.erase(0, name.find_first_not_of(L' '));
        name.erase(name.find_last_not_of(L' ') + 1);
        return name;
    };
    DialogSpec spec;
    spec.heading = Text::Get(IDS_APPS_FOLDER_HEADING);
    spec.message = Text::Get(IDS_APPS_FOLDER_TEXT);
    spec.fields = {{Text::Get(IDS_APPS_FOLDER_FIELD), current.empty() ? std::wstring(Config::kAppTitle) : current, Config::kAppTitle}};
    if (!current.empty()) spec.extra = Text::Get(IDS_APPS_FOLDER_NONE);
    spec.validate = [trimmed](const std::vector<std::wstring>& v) -> std::optional<std::wstring> {
        if (Install::IsAppsFolderName(trimmed(v[0]))) return std::nullopt;
        return Text::Get(IDS_APPS_FOLDER_BAD);
    };
    const auto result = RunDialog(m_hwnd, spec);
    if (result.button == 0) return;
    const std::wstring name = result.button == 2 ? std::wstring() : trimmed(result.values[0]);
    if (auto r = Host::SetAppsFolder(name); !r) {
        Log(Level::Error, r.error());
        return;
    }
    Log(Level::Info, name.empty() ? Text::Get(IDS_LOG_APPS_FOLDER_OFF) : Text::Format(IDS_LOG_APPS_FOLDER_ON, name));
}

void MainWindow::ChangeFolder() {
    ComPtr<IFileOpenDialog> dialog;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(dialog.GetAddressOf())))) return;
    DWORD options = 0;
    dialog->GetOptions(&options);
    dialog->SetOptions(options | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dialog->SetTitle(Text::Get(IDS_FOLDER_PICK).c_str());
    ComPtr<IShellItem> start;
    std::error_code ec;
    const std::filesystem::path existing = std::filesystem::exists(m_folder, ec) ? m_folder : m_folder.parent_path();
    if (SUCCEEDED(SHCreateItemFromParsingName(existing.c_str(), nullptr, IID_PPV_ARGS(start.GetAddressOf())))) dialog->SetFolder(start.Get());
    const HRESULT shown = dialog->Show(m_hwnd);
    if (FAILED(shown)) return;
    ComPtr<IShellItem> item;
    PWSTR path = nullptr;
    if (FAILED(dialog->GetResult(item.GetAddressOf())) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path))) return;
    std::filesystem::path chosen = path;
    CoTaskMemFree(path);
    // A new, empty folder for WSA-Next inside the chosen one, unless it already is one.
    if (!std::filesystem::exists(chosen / Config::kStateFile, ec) && !std::filesystem::is_empty(chosen, ec))
        chosen /= Config::kInstallFolder;
    m_folder = chosen;
    Settings::Write(L"InstallFolder", m_folder.wstring());
    m_state = Core::ReadState(m_folder);
    UpdatePlan();
    StatusFromPlan();
    UpdateControls();
}

// ---------------------------------------------------------------------------
// Language
// ---------------------------------------------------------------------------
void MainWindow::SetLanguage(UINT command) {
    const std::wstring code = command == CmdLanguageAuto                         ? std::wstring(L"auto")
                              : command - CmdLanguageFirst < m_languages.size() ? m_languages[command - CmdLanguageFirst].code
                                                                                 : std::wstring();
    if (code.empty() || !Text::Use(code, true)) return;
    ApplyLanguage();
    Log(Level::Info, Text::Format(IDS_LANGUAGE_CHANGED, LanguageName(Text::Current())));
}

void MainWindow::ToggleApps() {
    if (Can(CmdApps)) m_apps.Open(!m_apps.IsOpen());
}

AppsPanel::Hooks MainWindow::AppsHooks() {
    AppsPanel::Hooks hooks;
    hooks.log = [this](Level level, const std::wstring& text) {
        Log(level, text);
        if (level != Level::Info) SetStatus(level, text);
    };
    hooks.pick = [this] { PickApk(); };
    hooks.dropped = [this](HDROP drop) { DroppedFiles(drop); };
    hooks.menu = [this](POINT screen) { m_menu.TrackContext(m_hwnd, m_appMenu, screen); };
    hooks.toggled = [this](bool open) {  // the panel starts closed in every session
        FitApps(open);
        HWND button = GetDlgItem(m_hwnd, CmdApps);
        InvalidateRect(button, nullptr, FALSE);
        ButtonStateChanged(CmdApps);
        // Closed while it had the keyboard: the keyboard goes to the button that opens it again.
        if (!open && (!GetFocus() || GetFocus() == m_apps.hwnd())) SetFocus(button);
    };
    return hooks;
}

void MainWindow::SetTheme(ThemeMode mode) {
    SetThemeMode(mode);
    ApplyTheme();
}

// The palette may have changed (View > Theme, or Windows' app mode with "Follow Windows"): the
// title bar and backdrop, the menus (their background brush) and every surface are redone.
void MainWindow::ApplyTheme() {
    ApplyBackdrop(m_hwnd);
    m_menu.Reset();
    BuildMenus();
    Layout();
    m_apps.Relayout();
    RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_FRAME | RDW_ALLCHILDREN);
}

std::wstring MainWindow::LanguageName(const std::wstring& code) const {
    for (const auto& l : m_languages)
        if (l.code == code) return l.name;
    return code;
}

// Everything that shows text is rebuilt; layout follows (labels change width, buttons stay equal).
void MainWindow::ApplyLanguage() {
    m_menu.Reset();
    BuildMenus();
    m_apps.Relayout();
    m_log.Relayout();
    for (const ButtonSpec& b : kButtons)
        if (b.text) SetWindowTextW(GetDlgItem(m_hwnd, static_cast<int>(b.id)), Text::Get(b.text).c_str());
    SetWindowTextW(GetDlgItem(m_hwnd, CmdSourceMenu), SourceSummary().c_str());
    UpdatePlan();
    if (!m_busy) StatusFromPlan();
    Layout();
    RedrawWindow(m_hwnd, nullptr, nullptr, RDW_INVALIDATE | RDW_ALLCHILDREN);
    m_access.ChildrenChanged();
}

// ---------------------------------------------------------------------------
// Help
// ---------------------------------------------------------------------------
void MainWindow::ShowCommandLineHelp() {
    DialogSpec spec;
    spec.heading = Text::Get(IDS_CLI_HEADING);
    spec.message = Text::Format(IDS_HELP_MESSAGE, Config::kExeName);
    spec.monospace = Cli::HelpText();  // the command line is English, so is its help
    spec.ok = Text::Get(IDS_CLOSE);
    spec.cancelButton = false;
    spec.extra = Text::Get(IDS_COPY);
    spec.width = 720;
    const auto result = RunDialog(m_hwnd, spec);
    if (result.button == 2) CopyToClipboard(m_hwnd, spec.monospace);
}

void MainWindow::ShowAbout() {
    Inform(m_hwnd, Text::Get(IDS_ABOUT_HEADING),
           Text::Format(IDS_ABOUT_TEXT, Config::kAppTitle, Config::kAppVersion, Config::kCopyright, Config::kGitHubRepo));
}

}  // namespace WN::Ui
