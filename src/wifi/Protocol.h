// WSA-Next © 2026 Marek Wesołowski - wesmar
// The Wi-Fi bridge between this host (wifi/WifiBridge) and wsa-wifi in Android, over vsock port
// "WSWF". Frames: a Header, then `length` bytes. The host sends the Wi-Fi connection Windows
// reports (kConnection: a Connection) whenever it changes, and the access points Windows knows
// after each scan (kScan: Bss records, each followed by its information elements) or kScanFailed.
// Android asks for a scan with kScanRequest (no payload). Kept in step with
// android/device/wsa/wsa_x86_64/wifi/protocol.h.
#pragma once
#include <cstdint>

namespace WN::Wifi {

inline constexpr std::uint32_t kPort = 0x57535746;   // "WSWF"
inline constexpr std::uint32_t kMagic = 0x46575357;  // "WSWF" as bytes on the wire
inline constexpr std::uint16_t kVersion = 2;
inline constexpr std::uint32_t kMaxBss = 256;
inline constexpr std::uint32_t kMaxIeLength = 4096;
inline constexpr std::uint32_t kMaxPayload = 1u << 20;

enum Type : std::uint16_t { kConnection = 1, kScan = 2, kScanRequest = 3, kScanFailed = 4 };

struct Header {
    std::uint32_t magic = kMagic;
    std::uint16_t type = 0;
    std::uint16_t version = kVersion;
    std::uint32_t length = 0;  // bytes after the header
};
static_assert(sizeof(Header) == 12, "Header is 12 bytes on the wire");

struct Connection {
    std::int32_t rssi = 0;          // dBm
    std::uint32_t frequency = 0;    // MHz
    std::uint32_t linkMbps = 0;
    std::uint32_t standard = 0;     // Android's ScanResult.WIFI_STANDARD_*: 1 legacy, 4 11n, 5 11ac, 6 11ax, 7 11ad, 8 11be
    std::uint8_t ssidLength = 0;    // 1..32
    std::uint8_t ssid[32]{};
    std::uint8_t bssid[6]{};
    std::uint8_t reserved = 0;
};
static_assert(sizeof(Connection) == 56, "Connection is 56 bytes on the wire");

struct Bss {
    std::int32_t rssi = 0;          // dBm
    std::uint32_t frequency = 0;    // MHz
    std::uint32_t ageMs = 0;        // since Windows last heard the access point
    std::uint16_t capability = 0;   // the 802.11 capability information field
    std::uint16_t ieLength = 0;     // information element bytes after this record, up to kMaxIeLength
    std::uint8_t bssid[6]{};
    std::uint8_t ssidLength = 0;    // 0 (hidden) .. 32
    std::uint8_t reserved = 0;
    std::uint8_t ssid[32]{};
};
static_assert(sizeof(Bss) == 56, "Bss is 56 bytes on the wire");

}  // namespace WN::Wifi
