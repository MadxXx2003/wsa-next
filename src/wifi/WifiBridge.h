// WSA-Next © 2026 Marek Wesołowski - wesmar
// The PC's Wi-Fi for Android. WSA's VM has no Wi-Fi adapter (its network is eth0), so Android's
// WifiManager said Wi-Fi was off, and apps that check it before they go online, or read the SSID
// to set up a device, stopped there. This bridge sends wsa-wifi in Android the connection Windows
// reports through WlanApi (SSID, BSSID, signal, frequency, link speed, Wi-Fi standard), again
// whenever WLAN AutoConfig reports a change; Android's Wi-Fi service then answers with it.
// A PC without a Wi-Fi connection (on a cable) is reported as the network "VirtWifi", as Android's
// emulator does, since Android still reaches the Internet over eth0. Read only: nothing changes a
// network, on either side.
#pragma once
#include <stop_token>

namespace WN::Wifi {

// Serves Android's wsa-wifi until `stop` (connects whenever WSA runs).
void RunBridge(std::stop_token stop);

}  // namespace WN::Wifi
