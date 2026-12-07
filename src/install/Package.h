// WSA-Next © 2026 Marek Wesołowski - wesmar
// The WSA package in Windows: finding it, its dependencies, registering the unpacked folder,
// shutting WSA down and starting it. Calls block; run them on a worker thread (not the UI's STA).
#pragma once
#include "host/Guest.h"
#include "support/Common.h"
#include <filesystem>
#include <optional>
#include <string>
#include <vector>

namespace WN::Install {

struct PackageInfo {
    std::wstring fullName;
    std::wstring version;            // "2407.40000.4.0"
    std::filesystem::path location;  // folder the package was registered from; empty: that folder is gone
    bool developmentMode = false;    // registered from a folder (ours or another unpacked build)
};

// The WSA package of the current user, if any.
std::optional<PackageInfo> FindWsa();

// WSA registered for another Windows user of this PC and not for the current one: that user's
// account name and the folder it was registered from. Windows lets one user at a time register
// an unpacked package (a second one gets 0x80073CFB). Administrator; nullopt without the right.
struct OtherRegistration {
    std::wstring user;
    std::filesystem::path location;
};
std::optional<OtherRegistration> FindWsaOfOtherUser();

// Installs the dependency packages named in <folder>\AppxManifest.xml (VCLibs, UI.Xaml) from the
// "<Name>_<arch>.appx" files next to it (Config::kArch), when the installed version is older than required.
Result<> InstallDependencies(const std::filesystem::path& folder, const LogFn& log);

// Registers <folder>\AppxManifest.xml in development mode (the package keeps Microsoft's identity;
// an existing registration is updated in place and the user's data stays).
Result<> Register(const std::filesystem::path& folder, const LogFn& log);

// Defaults for a WSA that has no settings yet (a new installation); a choice already made in
// WSA's settings stays:
//  - developer mode off, as in the Microsoft Store version (WSA Settings showed it on);
//  - optional diagnostic data off: WSA waits at its first start until the user answers that
//    question, and with nothing left to send it to (WSA is discontinued) "no" is the answer
//    that changes nothing - it can be turned on in WSA's settings.
void DefaultWsaSettings();

// Removes the package registration (`keepData`: the Android data disk in LocalCache stays).
Result<> Unregister(const PackageInfo& package, bool keepData);

// Other packages of the current user registered in development mode (they need developer mode).
std::vector<std::wstring> OtherDevelopmentPackages();

// Waits until no program in `folder` runs any more (WSA's own processes: a WsaClient for each
// Android window, which keeps the package's DLLs open a moment after Android has shut down), and
// ends those still running after 20 s: their files are about to be replaced. WSA-Next.exe itself
// (this installer, the background host) is left alone.
void ReleaseFolder(const std::filesystem::path& folder);

// Windows deletes files at the next start by their names (PendingFileRenameOperations). A deletion
// of a file of `folder` that exists now (left by the removal of an older WSA-Next, or by Windows
// Installer for a file that was in use) would take the program installed since: such entries go.
// Administrator.
void CancelPendingDeletions(const std::filesystem::path& folder);

// Stops WSA without removing anything, to free what its VM holds (memory, CPU): Android shuts
// down the way WSA's own settings do it, the VM's end is awaited as a notification; a VM still
// running after 30 s is terminated. WSA starts again with the next Android app. Administrator.
Guest::VmStop Stop();

// Starts Android and shows its first app: the Play Store on the Google Play variant, Android's
// Settings otherwise. Opening WSA Settings would not start Android, and Windows learns of the
// Android apps (Start menu, installed apps) only once Android has run.
Result<> LaunchAndroid();
// Android's own Settings app (com.android.settings: networks, the SIM, apps, storage...), which WSA
// labels "Windows Subsystem for Android Settings" and lists nowhere else; starts Android if needed.
Result<> LaunchAndroidSettings();
Result<> OpenUri(const std::wstring& uri);  // also an Android app: "wsa://<package>"
// Hands Windows files to the Android app `package` as Android shares files (#93): WsaClient /share
// sends it content:// URIs with read access in ACTION_SEND (or SEND_MULTIPLE); starts Android if
// needed. WsaClient itself tells the user about files of a type the app does not take.
Result<> ShareWithAndroidApp(const std::wstring& package, const std::vector<std::filesystem::path>& files);

// Smart App Control enforces (Windows starts only signed or well-known programs; WSA's own
// binaries are unsigned files inside the package, #30).
[[nodiscard]] bool SmartAppControlOn();
// The processor's virtualization (Intel VT-x, AMD-V) is switched off in the BIOS/UEFI, so no
// virtual machine, WSA's included, can start. Always false on Windows on ARM.
[[nodiscard]] bool VirtualizationOffInFirmware();
// An Android app by its package name (starts Android first when it is not running).
Result<> LaunchApp(const std::wstring& package);
// Starts Android without showing an app ("wsa://system"), for work that needs it running.
Result<> StartAndroid();

// WSA's "Share user folders" (WSA Settings > Advanced settings > Experimental features, off by
// default): Windows shares the user's profile folder with Android (virtiofs tag "windows_user"),
// which shows it as /sdcard/Windows. Read by WSA when the VM starts, so a change takes effect at
// Android's next start. The same value WSA Settings writes (LocalSettings "UserFolderSharingEnabled").
[[nodiscard]] bool UserFolderSharing();
Result<> SetUserFolderSharing(bool enabled);
// The folder it shares: the one chosen in WSA Settings ("Change folder"), else the user's profile.
[[nodiscard]] std::filesystem::path SharedUserFolder();

// WSA's "Developer mode" (WSA Settings > Advanced settings; off in WSA-Next by default): adb reaches
// Android at kAdbAddress. SetDeveloperMode writes the setting, which WSA reads when Android starts;
// Host::SetDeveloperMode also applies it to a running Android and relays adb (host/AdbRelay.h).
// WSA Settings switches the same setting through WsaClient's private COM interface, which only it
// can use; OpenWsaDeveloperSettings opens that page.
inline constexpr wchar_t kAdbAddress[] = L"127.0.0.1:58526";
[[nodiscard]] bool DeveloperMode();
Result<> SetDeveloperMode(bool enabled);
Result<> OpenWsaDeveloperSettings();

// WSA's "Memory allocated to Windows Subsystem for Android" (WSA Settings > System): the VM's
// memory in bytes (LocalSettings "VMMemoryAllocation", UInt64), 0 for WSA's own default (no value).
// Read when the VM starts.
[[nodiscard]] std::uint64_t VmMemory();
Result<> SetVmMemory(std::uint64_t bytes);

// OpenGL ES 3.1 for Android (#8, experimental, off by default): OpenGL ES runs on the Vulkan backend
// of WSA-Next's ANGLE (WSA-Next's setting GraphicsBackend = "vulkan"; D3D11 and OpenGL ES 3.0
// otherwise, and also where the GPU's Vulkan driver cannot import gfxstream's textures). Read when
// Android starts.
[[nodiscard]] bool Gles31();
Result<> SetGles31(bool enabled);

// Vulkan for Android apps (#8, experimental, off by default): WSA's own D3D12 path through
// WSA-Next's Dozen, WSA's "Vulkan driver" (WSA Settings > Advanced settings > Experimental features)
// set to D3D12, which WsaClient reads from HKCU\Software\Microsoft\WSA VulkanDriver (0 none, WSA's
// default; 1 system default; 2 D3D12) when Android starts. Off removes WSA's choice. Separate from
// OpenGL ES 3.1: with Vulkan present Chrome draws through it on every GPU but Intel's, and its
// videos stay black through Dozen, so Vulkan is for the games and benchmarks that need it.
[[nodiscard]] bool VulkanForApps();
Result<> SetVulkanForApps(bool enabled);

}  // namespace WN::Install
