// WSA-Next © 2026 Marek Wesołowski - wesmar
// What WSA leaves in Windows outside its package registration. Removing the package takes its own
// registry and files with it, but WsaClient also writes, per user and on its own:
//   - a Start menu shortcut for every Android app (WsaClient.exe /launch wsa://<app>)
//   - an "Installed apps" entry for every Android app (HKCU ...\Uninstall\<app>), its
//     RegisteredApplications value and its file and link associations (HKCU\Software\Classes\wsa.*)
//   - notification settings of every Android app (<family>!<app>)
// and Windows keeps per-app records of its own (tiles, window sizes, privacy consent, the resource
// cache of the install folder, compatibility and "friendly name" caches of its executables).
// RemoveTraces touches none of them while a WSA package is still registered: they belong to it.
// RemoveAndroidAppTraces takes only those of one app that Android no longer has.
#pragma once
#include "support/Common.h"
#include <filesystem>
#include <string>
#include <string_view>
#include <vector>

namespace WN::Install {

struct TraceReport {
    unsigned shortcuts = 0;  // .lnk files deleted
    unsigned keys = 0;       // registry keys deleted (with their subkeys)
    unsigned values = 0;     // registry values deleted
};

// Removes the per-user traces listed above. `folder` is the install folder (Windows caches entries
// under its path). Never fails as a whole: what cannot be removed is reported through `log`.
TraceReport RemoveTraces(const std::filesystem::path& folder, const LogFn& log);

// %LOCALAPPDATA%\Packages\<family>: the Android data disk (apps, accounts, files) and WSA's state.
std::filesystem::path PackageDataFolder();

// A Start menu entry for Android's own Settings (com.android.settings), which WsaClient leaves out of
// the Android apps it lists: this user's, in the same form as WsaClient's entries (execution alias,
// "/launch wsa://com.android.settings", AppUserModelID com.android.settings). `name` is the entry's
// name; the icon is `iconFile`, icon number `iconIndex`. An earlier entry (another language) is
// replaced. Removed by RemoveAndroidSettingsShortcut, found by its target, whatever its name.
Result<> CreateAndroidSettingsShortcut(const std::wstring& name, const std::filesystem::path& iconFile, int iconIndex);
void RemoveAndroidSettingsShortcut();

// "Send to > <name>" for this user (#93): `exe` share, to which Explorer adds the selected files, all
// of them in one process; WSA-Next then asks for the Android app (gui/ShareMenu.h). An earlier entry
// (another language) is replaced. Removed by RemoveSendToShortcut, found by target and arguments.
Result<> CreateSendToShortcut(const std::wstring& name, const std::filesystem::path& exe);
void RemoveSendToShortcut();

// The Android apps WsaClient keeps records of in Windows (an "Installed apps" entry, a link or file
// association, an icon in WSA's package data): their package names, read without Android.
std::vector<std::wstring> AndroidAppTraces();
// Removes WsaClient's records of the Android app `package`: its "Installed apps" entry with its
// RegisteredApplications value, its link and file associations (wsa.* ProgIDs and the "Open with"
// references to them), its notification settings and its icons in WSA's package data. WsaClient
// leaves them behind when an app is removed (#40); call it only for a package Android does not have.
void RemoveAndroidAppTraces(const std::wstring& package);

// Android apps kept out of Windows (setting "AppsInWindows" off, Apk::RunAppsHiding; #51).
// %LOCALAPPDATA%\WSA-Next\Hidden apps: WsaClient's Start menu shortcuts moved out of the Start menu
// (WSA-Next's apps panel still lists and starts them from here).
std::filesystem::path HiddenShortcutsFolder();
// The Start menu folder chosen for the shortcuts of Android apps (setting "AppsFolder", #53): the
// Start menu's Programs folder \ <name>. Empty when there is none (they stay in the Start menu).
std::filesystem::path AppsStartMenuFolder();
// A usable name for it: one folder name without the characters Windows refuses in file names,
// not "." or "..", without a leading or trailing space or a trailing dot, at most 80 characters,
// and not the Startup folder.
bool IsAppsFolderName(std::wstring_view name);
// `hide`: WsaClient's "Installed apps" entries of Android apps get SystemComponent=1, which hides
// an entry from Settings > Apps and Programs and Features, and their RegisteredApplications values
// (Settings > Default apps) move under WSA-Next's settings. False puts back only what an earlier
// call took. Returns how many entries and values changed.
unsigned HideAndroidAppEntries(bool hide);

// Total size of the files below `folder` (0 when it does not exist).
std::uint64_t FolderSize(const std::filesystem::path& folder);

// Deletes `path` (file or folder tree). Disks of a VM that has just stopped may stay locked for a
// few seconds, so locked files are retried for up to `seconds`.
Result<> DeleteWithRetry(const std::filesystem::path& path, int seconds = 20);

}  // namespace WN::Install
