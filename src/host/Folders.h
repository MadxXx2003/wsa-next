// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows drives and folders in Android (the other direction of github.com/wesmar/wsa-next/discussions/90):
// settings "WindowsDrives" (every local drive, off by default) and "WindowsFolders" (the folders the
// user added), applied to the running host like Bluetooth.
//
// Windows has a file server for virtual machines of its own: the Plan9 server WSL's drvfs uses
// (p9fs::Plan9FileSystem in System32\vp9fs.dll). While something is shared and WSA runs, this host:
// - starts that server for WSA's VM on vsock port "WSP9" in a process of its own, "WSA-Next.exe
//   folders-server", with the user's rights but not an administrator's (what UAC gives the user's own
//   programs): Android reaches files as the user would in Explorer, whatever runs as root in Android;
// - adds every drive and folder to it as a share, and tells wsa-folders in Android over vsock
//   "WSFD" which ones to mount (device/wsa/wsa_x86_64/folders): drives at /sdcard/PC/C,
//   /sdcard/PC/D..., folders at /sdcard/PC/<the folder's name>;
// - follows changes of the settings while WSA runs, and ends it all with WSA or the settings.
// The files travel over vsock (9P2000.L) whatever WSA's network mode: nothing outside this PC
// reaches them.
#pragma once
#include <cstdint>
#include <stop_token>
#include <string>
#include <vector>

namespace WN::Host {

inline constexpr std::uint32_t kFoldersPort = 0x57534644;  // "WSFD": wsa-folders in Android
inline constexpr std::uint32_t kPlan9Port = 0x57535039;    // "WSP9": the Plan9 server, for WSA's VM

// One share: its folder's name in /sdcard/PC and the Windows path.
struct WindowsShare {
    std::wstring name;
    std::wstring path;
};

// What the settings share now: the local drives (with "WindowsDrives"), then the folders added, each
// with a name of its own. Any process.
[[nodiscard]] std::vector<WindowsShare> WindowsShares();

// Keeps the shares in Android while WSA runs, until `stop`.
void RunWindowsFolders(std::stop_token stop);

// The settings changed: a running RunWindowsFolders sends Android the new list.
void WindowsFoldersChanged();

// Body of "folders-server", the Plan9 server's process (started by RunWindowsFolders only).
int RunFolderServer();

}  // namespace WN::Host
