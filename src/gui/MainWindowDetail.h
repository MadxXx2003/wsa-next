// WSA-Next © 2026 Marek Wesołowski - wesmar
// Internal to the MainWindow*.cpp files: command identifiers, worker messages, layout constants.
#pragma once
#include "core/Install.h"
#include "gui/AppsPanel.h"
#include "gui/Widgets.h"
#include "host/Guest.h"
#include "support/Text.h"
#include <Windows.h>
#include <format>
#include <memory>
#include <string>
#include <utility>

namespace WN::Ui::MainWindowDetail {

inline constexpr wchar_t kClassName[] = L"WSANext.MainWindow";
inline constexpr UINT_PTR kAnimationTimer = 1;
inline constexpr UINT_PTR kLaunchTimer = 2;  // one shot: Launch got no Android window (MainWindow::WatchLaunch)
inline constexpr UINT kLaunchWaitMs = 20000;

enum : UINT {
    WM_APP_LOG = WM_APP + 1,  // lParam: LogMessage*
    WM_APP_PROGRESS,          // lParam: Core::Progress*
    WM_APP_DONE,              // lParam: DoneMessage*
    WM_APP_CONFIRM,           // lParam: const std::wstring* (sent, result 1 = yes)
    WM_APP_REFRESHED,         // lParam: RefreshMessage*
    WM_APP_HOST_CHANGED,      // the background host signaled a change (support/HostEvents.h)
    WM_APP_SCREENS_CHANGED,   // posted on a display change, once Windows has moved its windows
    WM_APP_ANDROID_SHOWN,     // an Android app's window appeared while a Launch was watched
};

// Android > Memory for Android: the sizes offered, in GB, in the order of CmdMemory4 ... CmdMemory16.
inline constexpr std::uint32_t kMemorySizesGb[] = {4, 6, 8, 12, 16};

enum Command : UINT {
    CmdInstall = 1000, CmdCancel, CmdLaunch, CmdCheck, CmdOpenFolder, CmdChangeFolder, CmdExit,
    CmdSourceMenu, CmdSourceLocal, CmdSourceMirror, CmdSourceGitHub, CmdSourceCustom, CmdReleases,
    CmdViewLog, CmdCopyLog, CmdClearLog, CmdExpand,
    CmdHelpCli, CmdAbout, CmdUninstall,
    CmdBtStart, CmdBtStop, CmdBtToggle, CmdBtAutostart, CmdBtLog, CmdStopWsa, CmdElevation, CmdElevationSu, CmdTray,
    CmdHelloRememberOff, CmdHelloRemember5, CmdHelloRemember30, CmdHelloRememberLock,  // Android > Remember Windows Hello
    CmdAndroidSettings,  // Android > Android settings (com.android.settings)
    CmdRegister,  // Google Play registration: Android > menu and the button in the "This PC" card
    CmdSupport,   // the "Support" button on the menu bar's line
    CmdUpdateApp,    // Help > Update WSA-Next, and the button left of "Support" while a newer one is out
    CmdUpdateCheck,  // Help > Check for updates automatically (the background host's look, core/Update.h)
    CmdElevationMagisk,  // Android > Magisk: root for apps through the official Magisk (core/Magisk.h)
    CmdShareFolders,     // Android > Share Windows folders: WSA's "Share user folders" (/sdcard/Windows)
    CmdInstallApk,       // File > Install Android app: an .apk, .apks, .apkm or .xapk file (also dropped on the window)
    CmdOpenSharedFolder, // Android > Open the shared folder (while Windows folders are shared)
    CmdDeveloperMode,    // Android > Developer mode (adb): WSA's own option
    CmdCopyAdb,          // Android > Copy the adb address (while developer mode is on)
    CmdMemoryDefault, CmdMemory4, CmdMemory6, CmdMemory8, CmdMemory12, CmdMemory16,  // Android > Memory for Android
    CmdBackup,           // File > Back up Android data (core/Backup.h)
    CmdRestore,          // File > Restore Android data
    CmdDiscardPrevious,  // File > Delete the data replaced by the last restore (while there is some)
    CmdGles31,           // Android > OpenGL ES 3.1 (experimental, Install::Gles31)
    CmdVulkanApps,       // Android > Vulkan for Android apps (experimental, Install::VulkanForApps)
    CmdThemeAuto,        // View > Theme: follow Windows / light / dark (Ui::SetThemeMode)
    CmdThemeLight,
    CmdThemeDark,
    CmdApps,             // View > Android apps and the "Apps" button: the apps panel (gui/AppsPanel.h)
    CmdAppLaunch, CmdAppUninstall, CmdAppClear, CmdAppStore, CmdAppShortcut, CmdAppCopy, CmdAppsRefresh,  // its context menu
    CmdStopWithLastWindow,  // Android > Stop WSA when the last Android window closes (host/LastWindow.h)
    CmdKeymapper,           // Android > Keys and mouse in games > on/off (Host::SetKeymapper, keymap/Session.h)
    CmdKeymapperHelp,       // ... > How it works: the shortcuts
    CmdKeymapImport,        // ... > Import a key map (keymap/Profile.h)
    CmdKeymapFolder,        // ... > Open the key maps folder
    CmdAppsInWindows,       // Android > Android apps in the Start menu and Settings (Host::SetAppsInWindows, #51)
    CmdAppsFolder,          // Android > Start menu folder for Android apps (Host::SetAppsFolder, #53)
    CmdAndroidDrive,        // Android > Android's storage as a drive in Windows (Host::SetAndroidDrive, #90)
    CmdWindowsDrives,       // Android > Windows drives in Android (Host::SetWindowsDrives, host/Folders.h)
    CmdWindowsFolderAdd,    // Android > Windows folders in Android > Add a folder (Host::AddWindowsFolder)
    CmdLanguageAuto = 1100, CmdLanguageFirst,  // View > language: automatic, then one per available language
    CmdLanguageLast = 1199,
    CmdWindowsFolderFirst = 1200,  // ... > Windows folders in Android: one per folder shared (a click removes it)
    CmdWindowsFolderLast = 1263,
};
static_assert(CmdWindowsFolderAdd < CmdLanguageAuto);
inline constexpr int kIdLog = 2001;
inline constexpr int kIdApps = 2002;

// The apps panel's context menu commands and what they do there.
inline constexpr std::pair<UINT, AppAction> kAppActions[] = {
    {CmdAppLaunch, AppAction::Launch},     {CmdAppUninstall, AppAction::Uninstall}, {CmdAppClear, AppAction::ClearData},
    {CmdAppStore, AppAction::Store},       {CmdAppShortcut, AppAction::Shortcut},   {CmdAppCopy, AppAction::CopyName},
    {CmdAppsRefresh, AppAction::Refresh},
};

struct LogMessage {
    Level level;
    std::wstring text;
};
struct DoneMessage {
    bool ok = false, canceled = false, restart = false;
    std::wstring error;
    bool removal = false, everything = false;  // an uninstallation (Core::Uninstall) instead of Core::Run
    std::size_t leftovers = 0;                 // removal: items that could not be removed
    std::optional<Guest::VmStop> stop;         // stopping WSA (Install::Stop) instead
    bool setup = false;                        // WSA-Next's own update (Core::Update) instead
    bool magisk = false;                       // the Magisk download of Magisk mode instead
    std::wstring magiskVersion;
    bool backup = false, restore = false;      // Android's data copied out or back (core/Backup.h) instead
    std::filesystem::path backupFolder;         // backup: the new backup's folder; restore: the one restored
};
struct RefreshMessage {
    Core::SystemInfo system;
    std::optional<Core::Manifest> manifest;
    std::wstring manifestError;
    std::uint64_t btAdapter = 0;  // address of the PC's Bluetooth adapter, 0 = none
    bool btAutostart = false;     // the bridge starts with Windows
};

// The worker hands objects to the UI thread through the message queue. If posting fails
// (window already gone) the unique_ptr still owns the object and frees it.
template <class T>
void PostOwned(HWND hwnd, UINT message, std::unique_ptr<T> payload) {
    if (PostMessageW(hwnd, message, 0, reinterpret_cast<LPARAM>(payload.get()))) (void)payload.release();
}
template <class T>
std::unique_ptr<T> TakeOwned(LPARAM lParam) {
    return std::unique_ptr<T>(reinterpret_cast<T*>(lParam));
}

inline std::wstring ProgressText(const Core::Progress& p) {
    if (p.permille < 0) return p.phase + L"\x2026";
    std::wstring text = std::format(L"{}%  \x00B7  ", p.permille / 10);
    if (p.steps > 1) text += std::format(L"{}/{}  ", p.step, p.steps);
    text += p.phase;
    if (p.total) text += std::format(L"  \x00B7  {} / {}", FormatBytes(p.done), FormatBytes(p.total));
    if (p.speed) text += std::format(L"  \x00B7  {}/s", FormatBytes(p.speed));
    if (p.eta > 0) text += L"  \x00B7  " + Text::Format(IDS_PROGRESS_LEFT, FormatDuration(static_cast<std::uint64_t>(p.eta)));
    return text;
}

// Every button of the window: command, string, look. The source "combo" gets its text at runtime.
struct ButtonSpec {
    UINT id;
    UINT text;  // string id, 0 = set later
    ButtonLook look;
};
inline const ButtonSpec kButtons[] = {
    {CmdSourceMenu, 0, {ButtonKind::Combo}},
    {CmdChangeFolder, IDS_BTN_CHANGE, {ButtonKind::Standard, Icon::Folder}},
    {CmdBtToggle, IDS_SYS_BLUETOOTH, {ButtonKind::Standard, Icon::Bluetooth, true, false, {}, Color::Bluetooth}},
    {CmdCancel, IDS_CANCEL, {ButtonKind::Standard, Icon::Cancel}},
    {CmdLaunch, IDS_BTN_LAUNCH, {ButtonKind::Standard, Icon::Play}},
    {CmdInstall, IDS_BTN_INSTALL, {ButtonKind::Accent, Icon::Download}},
    {CmdRegister, IDS_BTN_REGISTER, {ButtonKind::Standard, Icon::OpenInNew}},  // in the "This PC" card
    {CmdExpand, IDS_BTN_LOG, {ButtonKind::Expander, 0, false}},
    // On the menu bar's line, in the order they stand there (left to right), which is the Tab order.
    // The apps panel; glows while the panel is open.
    {CmdApps, IDS_BTN_APPS, {ButtonKind::Standard, Icon::AllApps, false}},
    // Shown only while a newer WSA-Next is out: left of "Support".
    {CmdUpdateApp, IDS_BTN_APP_UPDATE, {ButtonKind::Accent, Icon::Sync}},
    // Last; on the window background, a quiet button: its heart is grey like the other icons and
    // turns sponsor pink only under the mouse (green stays for actions and status).
    {CmdSupport, IDS_BTN_SUPPORT, {ButtonKind::Standard, Icon::HeartFill, false, false, {}, {}, {}, Color::Support}},
};

// Layout, in DIP (scaled with the window DPI).
inline constexpr float kMargin = 12, kPad = 14, kButtonW = 120, kButtonH = 30, kRowH = 26, kGap = 8;
// The apps panel beside the cards: this share of the window's width, within these bounds.
inline constexpr float kAppsShare = 0.31f, kAppsMinW = 320, kAppsMaxW = 440;
inline constexpr float kBarH = 28, kLogH = 180, kRadius = 8;
inline constexpr float kLogMinH = 110;  // the log's height in the smallest window that shows it
// Inside the cards.
inline constexpr float kTitleH = 30, kMetaH = 20, kHeaderH = 22, kSystemRowH = 40, kComponentRowH = 24;

}  // namespace WN::Ui::MainWindowDetail
