// WSA-Next © 2026 Marek Wesołowski - wesmar
// Main window: menu bar, context menus, accelerators and the enabled / checked state of items.
#include "gui/MainWindow.h"
#include "gui/MainWindowDetail.h"
#include "core/Update.h"
#include "host/Folders.h"
#include "host/Host.h"
#include "install/Package.h"
#include "support/Config.h"
#include "support/Text.h"
#include <algorithm>
#include <format>

namespace WN::Ui {
using namespace MainWindowDetail;

void MainWindow::BuildMenus() {
    auto& m = m_menu;
    auto item = [&m](HMENU menu, UINT id, UINT text, const wchar_t* shortcut = L"", bool radio = false) {
        m.AddItem(menu, id, Text::Get(text), shortcut, radio);
    };

    HMENU file = m.AddMenu(Text::Get(IDS_MENU_FILE));
    item(file, CmdInstall, IDS_MI_INSTALL, L"Ctrl+I");
    item(file, CmdCancel, IDS_CANCEL, L"Esc");
    item(file, CmdCheck, IDS_MI_CHECK, L"F5");
    m.AddSeparator(file);
    item(file, CmdLaunch, IDS_MI_LAUNCH, L"Ctrl+R");
    item(file, CmdStopWsa, IDS_MI_STOP_WSA, L"Ctrl+Shift+R");
    item(file, CmdInstallApk, IDS_MI_INSTALL_APK, L"Ctrl+O");
    item(file, CmdOpenFolder, IDS_MI_OPEN_FOLDER);
    item(file, CmdChangeFolder, IDS_MI_CHANGE_FOLDER);
    m.AddSeparator(file);
    item(file, CmdBackup, IDS_MI_BACKUP);
    item(file, CmdRestore, IDS_MI_RESTORE);
    item(file, CmdDiscardPrevious, IDS_MI_DISCARD_PREVIOUS);
    m.AddSeparator(file);
    item(file, CmdUninstall, IDS_MI_UNINSTALL);
    m.AddSeparator(file);
    item(file, CmdExit, IDS_MI_EXIT, L"Ctrl+Q");

    m_sourceMenu = m.AddMenu(Text::Get(IDS_MENU_SOURCE));
    item(m_sourceMenu, CmdSourceGitHub, IDS_MI_SRC_GITHUB, L"", true);
    item(m_sourceMenu, CmdSourceMirror, IDS_MI_SRC_MIRROR, L"", true);
    item(m_sourceMenu, CmdSourceLocal, IDS_MI_SRC_LOCAL, L"", true);
    item(m_sourceMenu, CmdSourceCustom, IDS_MI_SRC_CUSTOM, L"Ctrl+E", true);
    m.AddSeparator(m_sourceMenu);
    item(m_sourceMenu, CmdReleases, IDS_MI_RELEASES);

    HMENU bluetooth = m.AddMenu(Text::Get(IDS_MENU_BLUETOOTH));
    item(bluetooth, CmdBtStart, IDS_MI_BT_START, L"Ctrl+B");
    item(bluetooth, CmdBtStop, IDS_MI_BT_STOP);
    m.AddSeparator(bluetooth);
    item(bluetooth, CmdBtAutostart, IDS_MI_BT_AUTOSTART);
    m.AddSeparator(bluetooth);
    item(bluetooth, CmdBtLog, IDS_MI_BT_LOG);

    HMENU android = m.AddMenu(Text::Get(IDS_MENU_ANDROID));
    item(android, CmdAndroidSettings, IDS_MI_ANDROID_SETTINGS);
    item(android, CmdRegister, IDS_TRAY_REGISTER);
    item(android, CmdShareFolders, IDS_MI_SHARE_FOLDERS);
    item(android, CmdOpenSharedFolder, IDS_MI_OPEN_SHARED);
    item(android, CmdWindowsDrives, IDS_MI_WINDOWS_DRIVES);
    m_foldersMenu = m.AddSubmenu(android, Text::Get(IDS_MI_WINDOWS_FOLDERS));
    item(m_foldersMenu, CmdWindowsFolderAdd, IDS_MI_WINDOWS_FOLDER_ADD);  // the folders go above it as it opens
    m.AddSeparator(android);
    item(android, CmdDeveloperMode, IDS_MI_DEV_MODE);
    item(android, CmdCopyAdb, IDS_MI_COPY_ADB);
    HMENU memory = m.AddSubmenu(android, Text::Get(IDS_MI_MEMORY));
    item(memory, CmdMemoryDefault, IDS_MI_MEMORY_DEFAULT, L"", true);
    for (std::size_t i = 0; i < std::size(kMemorySizesGb); ++i)
        m.AddItem(memory, static_cast<UINT>(CmdMemory4 + i), Text::Format(IDS_MI_MEMORY_GB, kMemorySizesGb[i]), {}, true);
    item(android, CmdGles31, IDS_MI_GLES31);  // built on WSA-Next's own host graphics libraries
    item(android, CmdVulkanApps, IDS_MI_VULKAN_APPS);
    m.AddSeparator(android);
    item(android, CmdElevation, IDS_MI_ELEVATION);
    item(android, CmdElevationSu, IDS_MI_ELEVATION_SU);
    item(android, CmdElevationMagisk, IDS_MI_ELEVATION_MAGISK);
    m.AddSeparator(android);
    HMENU remember = m.AddSubmenu(android, Text::Get(IDS_MI_HELLO_REMEMBER));
    item(remember, CmdHelloRememberOff, IDS_MI_HELLO_REMEMBER_OFF, L"", true);
    item(remember, CmdHelloRemember5, IDS_MI_HELLO_REMEMBER_5, L"", true);
    item(remember, CmdHelloRemember30, IDS_MI_HELLO_REMEMBER_30, L"", true);
    item(remember, CmdHelloRememberLock, IDS_MI_HELLO_REMEMBER_LOCK, L"", true);
    m.AddSeparator(android);
    item(android, CmdStopWithLastWindow, IDS_MI_STOP_WITH_LAST_WINDOW);
    item(android, CmdTray, IDS_MI_TRAY);
    item(android, CmdAppsInWindows, IDS_MI_APPS_IN_WINDOWS);
    item(android, CmdAppsFolder, IDS_MI_APPS_FOLDER);
    item(android, CmdAndroidDrive, IDS_MI_ANDROID_DRIVE);
    m.AddSeparator(android);
    HMENU keymapper = m.AddSubmenu(android, Text::Get(IDS_MI_KEYMAPPER));
    item(keymapper, CmdKeymapper, IDS_MI_KEYMAPPER_ON);
    item(keymapper, CmdKeymapperHelp, IDS_MI_KEYMAPPER_HELP);
    m.AddSeparator(keymapper);
    item(keymapper, CmdKeymapImport, IDS_MI_KEYMAP_IMPORT);
    item(keymapper, CmdKeymapFolder, IDS_MI_KEYMAP_FOLDER);

    HMENU view = m.AddMenu(Text::Get(IDS_MENU_VIEW));
    item(view, CmdApps, IDS_MI_APPS, L"Ctrl+P");
    m.AddSeparator(view);
    item(view, CmdViewLog, IDS_MI_LOG, L"Ctrl+L");
    item(view, CmdCopyLog, IDS_MI_COPY_LOG);
    item(view, CmdClearLog, IDS_MI_CLEAR_LOG);
    m.AddSeparator(view);
    HMENU theme = m.AddSubmenu(view, Text::Get(IDS_MI_THEME));
    item(theme, CmdThemeAuto, IDS_MI_THEME_AUTO, L"", true);
    item(theme, CmdThemeLight, IDS_MI_THEME_LIGHT, L"", true);
    item(theme, CmdThemeDark, IDS_MI_THEME_DARK, L"", true);
    // Language: follow Windows, or English (built in) / one of the language files, each named in itself
    // and with its coverage, so a half-done translation is visible. A long list is shared evenly
    // among columns (kRows at most each) laid out as a grid: every column starts with two rows -
    // "Windows language" and a line in the first, an empty row and a line in the others - so the
    // languages stand row by row.
    HMENU language = m.AddSubmenu(view, Text::Get(IDS_MI_LANGUAGE));
    m_languages = Text::Available();
    const std::size_t count = std::min<std::size_t>(m_languages.size(), CmdLanguageLast - CmdLanguageFirst + 1);
    constexpr std::size_t kRows = 12;
    const std::size_t columns = std::max<std::size_t>(1, (count + kRows - 1) / kRows);
    const std::size_t rows = std::max<std::size_t>(1, (count + columns - 1) / columns);
    m.AddItem(language, CmdLanguageAuto, Text::Format(IDS_LANGUAGE_AUTO, LanguageName(Text::Detect())), {}, true);
    m.AddSeparator(language);
    for (std::size_t i = 0; i < count; ++i) {
        if (i > 0 && i % rows == 0) {
            m.AddSeparator(language, true, true);
            m.AddSeparator(language);
        }
        const Text::Language& l = m_languages[i];
        m.AddItem(language, static_cast<UINT>(CmdLanguageFirst + i), l.name, l.code == L"en" ? std::wstring() : std::format(L"{}%", l.Coverage()),
                  true);
    }

    HMENU help = m.AddMenu(Text::Get(IDS_MENU_HELP));
    item(help, CmdUpdateApp, IDS_MI_UPDATE_APP);
    item(help, CmdUpdateCheck, IDS_MI_UPDATE_CHECK);
    m.AddSeparator(help);
    item(help, CmdHelpCli, IDS_MI_HELP_CLI, L"F1");
    item(help, CmdAbout, IDS_MI_ABOUT);

    m_logMenu = m.CreatePopup();
    item(m_logMenu, CmdCopyLog, IDS_MI_COPY_LOG, L"Ctrl+C");
    item(m_logMenu, CmdClearLog, IDS_MI_CLEAR_LOG);

    // An app in the apps panel: its "More" button, a right click, Shift+F10.
    m_appMenu = m.CreatePopup();
    item(m_appMenu, CmdAppLaunch, IDS_MI_APP_LAUNCH, L"Enter");
    item(m_appMenu, CmdAppStore, IDS_MI_APP_STORE);
    item(m_appMenu, CmdAppShortcut, IDS_MI_APP_SHORTCUT);
    item(m_appMenu, CmdAppCopy, IDS_MI_APP_COPY);
    m.AddSeparator(m_appMenu);
    item(m_appMenu, CmdAppClear, IDS_MI_APP_CLEAR);
    item(m_appMenu, CmdAppUninstall, IDS_MI_APP_UNINSTALL, L"Del");
    m.AddSeparator(m_appMenu);
    item(m_appMenu, CmdAppsRefresh, IDS_MI_APPS_REFRESH);

    RECT client{};
    GetClientRect(m_hwnd, &client);
    if (client.right > 0) Layout();  // the menu bar width depends on the language
}

void MainWindow::BuildAccelerators() {
    ACCEL keys[] = {
        {FVIRTKEY | FCONTROL, 'I', CmdInstall}, {FVIRTKEY, VK_F5, CmdCheck},          {FVIRTKEY | FCONTROL, 'R', CmdLaunch},
        {FVIRTKEY | FCONTROL, 'O', CmdInstallApk}, {FVIRTKEY | FCONTROL, 'P', CmdApps},
        {FVIRTKEY | FCONTROL, 'Q', CmdExit},    {FVIRTKEY | FCONTROL, 'E', CmdSourceCustom}, {FVIRTKEY | FCONTROL, 'L', CmdViewLog},
        {FVIRTKEY, VK_F1, CmdHelpCli},          {FVIRTKEY | FCONTROL, 'B', CmdBtStart},      {FVIRTKEY | FCONTROL | FSHIFT, 'R', CmdStopWsa},
    };
    m_accel.reset(CreateAcceleratorTableW(keys, static_cast<int>(std::size(keys))));
}

// Android > Windows folders in Android: the folders added, each with the place it has in Android, then
// "Add a folder". A click on a folder removes it.
void MainWindow::FillWindowsFolders() {
    m_menu.Clear(m_foldersMenu);
    m_folderItems = Host::WindowsFolders();
    if (m_folderItems.size() > CmdWindowsFolderLast - CmdWindowsFolderFirst + 1) m_folderItems.resize(CmdWindowsFolderLast - CmdWindowsFolderFirst + 1);
    const std::vector<Host::WindowsShare> shares = Host::WindowsShares();
    for (std::size_t i = 0; i < m_folderItems.size(); ++i) {
        std::wstring where;
        for (const Host::WindowsShare& share : shares)
            if (_wcsicmp(share.path.c_str(), m_folderItems[i].c_str()) == 0) where = L"PC/" + share.name;
        m_menu.AddItem(m_foldersMenu, static_cast<UINT>(CmdWindowsFolderFirst + i), m_folderItems[i], where);
    }
    if (!m_folderItems.empty()) m_menu.AddSeparator(m_foldersMenu);
    m_menu.AddItem(m_foldersMenu, CmdWindowsFolderAdd, Text::Get(IDS_MI_WINDOWS_FOLDER_ADD));
}

// Enabled / checked state of every item of `menu`, from the same rules as the buttons.
void MainWindow::ApplyMenuState(HMENU menu) const {
    const std::wstring source = SourceKey();
    const bool automatic = Text::Automatic();
    const std::wstring language = Text::Current();
    const std::uint32_t remember = Host::HelloRememberMinutes();
    const std::uint64_t memory = Install::VmMemory();
    const ThemeMode theme = GetThemeMode();
    for (int i = 0; i < GetMenuItemCount(menu); ++i) {
        const UINT id = GetMenuItemID(menu, i);
        if (id == static_cast<UINT>(-1) || id == 0) continue;  // separator or submenu
        EnableMenuItem(menu, id, MF_BYCOMMAND | (Can(id) ? MF_ENABLED : MF_GRAYED));
        bool checked = false;
        if (id == CmdLanguageAuto) {
            checked = automatic;
        } else if (id >= CmdWindowsFolderFirst && id <= CmdWindowsFolderLast) {
            checked = true;  // shared: a click removes it
        } else if (id >= CmdLanguageFirst && id <= CmdLanguageLast) {
            const std::size_t index = id - CmdLanguageFirst;
            checked = !automatic && index < m_languages.size() && m_languages[index].code == language;
        } else {
            switch (id) {
            case CmdUpdateCheck: checked = Core::Update::AutomaticCheck(); break;
            case CmdSourceGitHub: checked = source == L"github"; break;
            case CmdSourceMirror: checked = source == L"mirror"; break;
            case CmdSourceLocal: checked = source == L"local"; break;
            case CmdSourceCustom: checked = source == L"custom"; break;
            case CmdViewLog: checked = m_logVisible; break;
            case CmdApps: checked = m_apps.IsOpen(); break;
            case CmdBtAutostart: checked = m_btAutostart; break;
            case CmdElevation: checked = Host::ElevationEnabled(); break;
            case CmdElevationSu: checked = Host::ElevationSuEnabled() && !Host::MagiskEnabled(); break;
            case CmdElevationMagisk: checked = Host::MagiskEnabled(); break;
            case CmdShareFolders: checked = Install::UserFolderSharing(); break;
            case CmdDeveloperMode: checked = Install::DeveloperMode(); break;
            case CmdGles31: checked = Install::Gles31(); break;
            case CmdVulkanApps: checked = Install::VulkanForApps(); break;
            case CmdThemeAuto: checked = theme == ThemeMode::Automatic; break;
            case CmdThemeLight: checked = theme == ThemeMode::Light; break;
            case CmdThemeDark: checked = theme == ThemeMode::Dark; break;
            case CmdMemoryDefault: checked = memory == 0; break;
            case CmdMemory4: case CmdMemory6: case CmdMemory8: case CmdMemory12: case CmdMemory16:
                checked = memory == std::uint64_t{kMemorySizesGb[id - CmdMemory4]} << 30;
                break;
            case CmdTray: checked = Host::TrayEnabled(); break;
            case CmdStopWithLastWindow: checked = Host::StopWithLastWindowEnabled(); break;
            case CmdKeymapper: checked = Host::KeymapperEnabled(); break;
            case CmdAppsInWindows: checked = Host::AppsInWindowsEnabled(); break;
            case CmdAppsFolder: checked = !Host::AppsFolder().empty(); break;
            case CmdAndroidDrive: checked = Host::AndroidDriveEnabled(); break;
            case CmdWindowsDrives: checked = Host::WindowsDrivesEnabled(); break;
            case CmdHelloRememberOff: checked = remember == 0; break;
            case CmdHelloRemember5: checked = remember == 5; break;
            case CmdHelloRemember30: checked = remember == 30; break;
            case CmdHelloRememberLock: checked = remember == Host::kHelloUntilLocked; break;
            default: continue;
            }
        }
        CheckMenuItem(menu, id, MF_BYCOMMAND | (checked ? MF_CHECKED : MF_UNCHECKED));
    }
}

void MainWindow::ShowContextMenu(HWND target, POINT screen) {
    if (target == m_log.hwnd()) m_menu.TrackContext(m_hwnd, m_logMenu, screen);
}

}  // namespace WN::Ui
