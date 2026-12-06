// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows' privacy switches for WSA's microphone and camera. Android asks its own permission, but an
// app that has it still gets nothing while Windows blocks the device for the WSA package: WsaClient
// opens the PC's microphone and camera only with Windows' consent (Settings > Privacy & security >
// Microphone, Camera). Windows asks the first time WSA uses them; a "No", or a prompt closed or
// missed, blocks the device for every Android app, while Android still shows the permission as
// allowed. Windows keeps the consent in its CapabilityAccessManager store and mirrors it in the
// registry (ConsentStore), which is read here; a write there changes nothing.
#pragma once
#include <stop_token>
#include <string>

namespace WN::Install {

enum class Device { Microphone, Camera };

enum class Access {
    Allowed,
    Ask,             // Windows asks when WSA first uses it
    BlockedForWsa,   // the switch for WSA is off
    BlockedForApps,  // "Let apps access your microphone" (camera) is off for this user
    BlockedOnPc,     // off for every user of this PC, or by a policy
    Unknown,         // WSA was never registered for this user
};

[[nodiscard]] Access DeviceAccess(Device device);
[[nodiscard]] constexpr bool Blocked(Access access) {
    return access == Access::BlockedForWsa || access == Access::BlockedForApps || access == Access::BlockedOnPc;
}

// The page of Windows' Settings with the device's switches.
[[nodiscard]] const wchar_t* SettingsPage(Device device);

// Until `stop`: signals the host's change notice (support/HostEvents.h) whenever Windows changes
// this user's consent for the microphone or camera. Waits on registry change notifications.
void WatchDeviceAccess(std::stop_token stop);

}  // namespace WN::Install
