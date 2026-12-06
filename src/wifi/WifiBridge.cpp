// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <wlanapi.h>
#include "wifi/WifiBridge.h"
#include "host/Guest.h"
#include "support/Handle.h"
#include "wifi/Protocol.h"
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <optional>
#include <thread>
#include <vector>

#pragma comment(lib, "wlanapi.lib")

namespace WN::Wifi {
namespace {

// A PC without a Wi-Fi connection: Android still reaches the Internet over eth0, so Wi-Fi reads as
// connected, to the network Android's emulator names the same way.
constexpr char kWiredName[] = "VirtWifi";
constexpr std::uint8_t kWiredBssid[6] = {0x02, 0x00, 0x00, 0x00, 0x01, 0x00};
constexpr std::uint32_t kWiredFrequency = 2437;  // channel 6

Connection WiredConnection() {
    Connection connection;
    connection.ssidLength = sizeof kWiredName - 1;
    std::memcpy(connection.ssid, kWiredName, connection.ssidLength);
    std::memcpy(connection.bssid, kWiredBssid, sizeof kWiredBssid);
    connection.rssi = -50;
    connection.frequency = kWiredFrequency;
    connection.linkMbps = 1000;
    connection.standard = 1;
    return connection;
}

// Windows' PHY type as Android's ScanResult.WIFI_STANDARD_*.
std::uint32_t Standard(DOT11_PHY_TYPE phy) {
    switch (static_cast<int>(phy)) {
    case 7: return 4;   // HT, 802.11n
    case 8: return 5;   // VHT, 802.11ac
    case 9: return 7;   // DMG, 802.11ad
    case 10: return 6;  // HE, 802.11ax
    case 11: return 8;  // EHT, 802.11be
    case 2: case 4: case 5: case 6: return 1;  // DSSS, OFDM (a), HR-DSSS (b), ERP (g)
    default: return 0;
    }
}

// The centre frequency of the access point `bssid` from WLAN AutoConfig's list, else from the channel
// (2.4 and 5 GHz; 6 GHz channel numbers overlap, only the list knows them).
std::uint32_t Frequency(HANDLE wlan, const GUID& iface, const std::uint8_t (&bssid)[6]) {
    std::uint32_t mhz = 0;
    PWLAN_BSS_LIST list = nullptr;
    if (WlanGetNetworkBssList(wlan, &iface, nullptr, dot11_BSS_type_any, FALSE, nullptr, &list) == ERROR_SUCCESS) {
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
            const WLAN_BSS_ENTRY& entry = list->wlanBssEntries[i];
            if (std::memcmp(entry.dot11Bssid, bssid, sizeof bssid) == 0) {
                mhz = entry.ulChCenterFrequency / 1000;  // kHz
                break;
            }
        }
        WlanFreeMemory(list);
    }
    if (mhz) return mhz;
    DWORD size = 0;
    ULONG* channel = nullptr;
    if (WlanQueryInterface(wlan, &iface, wlan_intf_opcode_channel_number, nullptr, &size, reinterpret_cast<void**>(&channel), nullptr) !=
        ERROR_SUCCESS)
        return 0;
    const ULONG number = *channel;
    WlanFreeMemory(channel);
    if (number >= 1 && number <= 13) return 2407 + 5 * number;
    if (number == 14) return 2484;
    if (number >= 32 && number <= 177) return 5000 + 5 * number;
    return 0;
}

// The connection of one interface WLAN AutoConfig calls connected. Since Windows 11 24H2 the SSID
// needs the location permission for desktop apps; without it the query fails and the PC counts as
// one without a Wi-Fi connection.
std::optional<Connection> ConnectionOf(HANDLE wlan, const GUID& iface) {
    DWORD size = 0;
    PWLAN_CONNECTION_ATTRIBUTES attributes = nullptr;
    if (WlanQueryInterface(wlan, &iface, wlan_intf_opcode_current_connection, nullptr, &size, reinterpret_cast<void**>(&attributes),
                           nullptr) != ERROR_SUCCESS)
        return std::nullopt;
    Connection connection;
    const WLAN_ASSOCIATION_ATTRIBUTES& association = attributes->wlanAssociationAttributes;
    connection.ssidLength = static_cast<std::uint8_t>(std::min<ULONG>(association.dot11Ssid.uSSIDLength, sizeof connection.ssid));
    std::memcpy(connection.ssid, association.dot11Ssid.ucSSID, connection.ssidLength);
    std::memcpy(connection.bssid, association.dot11Bssid, sizeof connection.bssid);
    connection.linkMbps = std::max(association.ulRxRate, association.ulTxRate) / 1000;  // kbps
    connection.standard = Standard(association.dot11PhyType);
    connection.rssi = static_cast<std::int32_t>(association.wlanSignalQuality) / 2 - 100;  // 0..100 as -100..-50 dBm
    WlanFreeMemory(attributes);
    if (connection.ssidLength == 0) return std::nullopt;
    LONG* rssi = nullptr;
    if (WlanQueryInterface(wlan, &iface, wlan_intf_opcode_rssi, nullptr, &size, reinterpret_cast<void**>(&rssi), nullptr) == ERROR_SUCCESS) {
        if (*rssi < 0 && *rssi >= -127) connection.rssi = *rssi;
        WlanFreeMemory(rssi);
    }
    connection.frequency = Frequency(wlan, iface, connection.bssid);
    return connection;
}

// The first connected Wi-Fi interface's connection.
std::optional<Connection> CurrentConnection(HANDLE wlan) {
    if (!wlan) return std::nullopt;
    PWLAN_INTERFACE_INFO_LIST list = nullptr;
    if (WlanEnumInterfaces(wlan, nullptr, &list) != ERROR_SUCCESS) return std::nullopt;
    std::optional<Connection> connection;
    for (DWORD i = 0; i < list->dwNumberOfItems && !connection; ++i)
        if (list->InterfaceInfo[i].isState == wlan_interface_state_connected)
            connection = ConnectionOf(wlan, list->InterfaceInfo[i].InterfaceGuid);
    WlanFreeMemory(list);
    return connection;
}

// Worth sending: anything but a signal that moved by less than 3 dB.
bool Changed(const Connection& a, const Connection& b) {
    if (std::abs(a.rssi - b.rssi) >= 3) return true;
    Connection x = a;
    x.rssi = b.rssi;
    return std::memcmp(&x, &b, sizeof x) != 0;
}

// The access points of one scan, as Bss records with their information elements.
class ScanList {
public:
    bool Add(const Bss& bss, const std::uint8_t* ies, std::size_t ieLength) {
        if (m_count == kMaxBss || m_payload.size() + sizeof bss + ieLength > kMaxPayload) return false;
        for (const auto& seen : m_bssids)  // the same access point heard by two adapters
            if (std::memcmp(seen.data(), bss.bssid, 6) == 0) return true;
        std::array<std::uint8_t, 6> bssid{};
        std::memcpy(bssid.data(), bss.bssid, 6);
        m_bssids.push_back(bssid);
        Bss record = bss;
        record.ieLength = static_cast<std::uint16_t>(ieLength);
        const auto* bytes = reinterpret_cast<const std::uint8_t*>(&record);
        m_payload.insert(m_payload.end(), bytes, bytes + sizeof record);
        if (ieLength) m_payload.insert(m_payload.end(), ies, ies + ieLength);
        ++m_count;
        return true;
    }
    const std::vector<std::uint8_t>& Payload() const { return m_payload; }

private:
    std::vector<std::uint8_t> m_payload;
    std::vector<std::array<std::uint8_t, 6>> m_bssids;
    std::uint32_t m_count = 0;
};

// Whole elements (id, length, body) up to kMaxIeLength, so that a long list never ends mid-element.
std::size_t WholeElements(const std::uint8_t* ies, std::size_t size) {
    std::size_t used = 0;
    while (used + 2 <= size) {
        const std::size_t next = used + 2 + ies[used + 1];
        if (next > size || next > kMaxIeLength) break;
        used = next;
    }
    return used;
}

// How long ago Windows heard the access point: its host timestamp is system time in 100 ns units.
// A value that does not read as a recent time counts as just now.
std::uint32_t AgeMs(ULONGLONG hostTimestamp) {
    FILETIME now{};
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG current = (static_cast<ULONGLONG>(now.dwHighDateTime) << 32) | now.dwLowDateTime;
    if (hostTimestamp == 0 || hostTimestamp > current) return 0;
    const ULONGLONG ms = (current - hostTimestamp) / 10000;
    return ms <= 3600 * 1000 ? static_cast<std::uint32_t>(ms) : 0;
}

void AddInterface(ScanList& scan, HANDLE wlan, const GUID& iface) {
    PWLAN_BSS_LIST list = nullptr;
    if (WlanGetNetworkBssList(wlan, &iface, nullptr, dot11_BSS_type_any, FALSE, nullptr, &list) != ERROR_SUCCESS) return;
    for (DWORD i = 0; i < list->dwNumberOfItems; ++i) {
        const WLAN_BSS_ENTRY& entry = list->wlanBssEntries[i];
        if (entry.dot11BssType != dot11_BSS_type_infrastructure) continue;
        Bss bss;
        bss.rssi = std::clamp<LONG>(entry.lRssi, -127, 0);
        bss.frequency = entry.ulChCenterFrequency / 1000;  // kHz
        bss.ageMs = AgeMs(entry.ullHostTimestamp);
        bss.capability = entry.usCapabilityInformation;
        std::memcpy(bss.bssid, entry.dot11Bssid, sizeof bss.bssid);
        bss.ssidLength = static_cast<std::uint8_t>(std::min<ULONG>(entry.dot11Ssid.uSSIDLength, sizeof bss.ssid));
        std::memcpy(bss.ssid, entry.dot11Ssid.ucSSID, bss.ssidLength);
        const auto* ies = reinterpret_cast<const std::uint8_t*>(&entry) + entry.ulIeOffset;
        if (!scan.Add(bss, ies, WholeElements(ies, entry.ulIeSize))) break;
    }
    WlanFreeMemory(list);
}

// VirtWifi as an open 802.11g access point, the network a PC without a Wi-Fi connection reads as.
void AddWired(ScanList& scan) {
    Bss bss;
    bss.rssi = -50;
    bss.frequency = kWiredFrequency;
    bss.capability = 0x0001;  // ESS
    std::memcpy(bss.bssid, kWiredBssid, sizeof kWiredBssid);
    bss.ssidLength = sizeof kWiredName - 1;
    std::memcpy(bss.ssid, kWiredName, bss.ssidLength);
    std::vector<std::uint8_t> ies = {0, bss.ssidLength};
    ies.insert(ies.end(), kWiredName, kWiredName + bss.ssidLength);
    const std::uint8_t rates[] = {1, 8, 0x82, 0x84, 0x8b, 0x96, 0x0c, 0x12, 0x18, 0x24, 3, 1, 6};  // rates, DS channel 6
    ies.insert(ies.end(), std::begin(rates), std::end(rates));
    scan.Add(bss, ies.data(), ies.size());
}

std::vector<std::uint8_t> ScanPayload(HANDLE wlan) {
    ScanList scan;
    if (!CurrentConnection(wlan)) AddWired(scan);
    PWLAN_INTERFACE_INFO_LIST list = nullptr;
    if (wlan && WlanEnumInterfaces(wlan, nullptr, &list) == ERROR_SUCCESS) {
        for (DWORD i = 0; i < list->dwNumberOfItems; ++i) AddInterface(scan, wlan, list->InterfaceInfo[i].InterfaceGuid);
        WlanFreeMemory(list);
    }
    return scan.Payload();
}

enum class ScanStart { Started, NoInterface, Refused };

// Asks every Wi-Fi interface to scan.
ScanStart StartScan(HANDLE wlan) {
    PWLAN_INTERFACE_INFO_LIST list = nullptr;
    if (!wlan || WlanEnumInterfaces(wlan, nullptr, &list) != ERROR_SUCCESS) return ScanStart::NoInterface;
    ScanStart result = list->dwNumberOfItems ? ScanStart::Refused : ScanStart::NoInterface;
    for (DWORD i = 0; i < list->dwNumberOfItems; ++i)
        if (WlanScan(wlan, &list->InterfaceInfo[i].InterfaceGuid, nullptr, nullptr, nullptr) == ERROR_SUCCESS) result = ScanStart::Started;
    WlanFreeMemory(list);
    return result;
}

bool SendAll(SOCKET s, const void* data, std::size_t size) {
    const auto* p = static_cast<const char*>(data);
    while (size) {
        const int n = send(s, p, static_cast<int>(std::min<std::size_t>(size, 1u << 16)), 0);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

bool RecvAll(SOCKET s, void* data, std::size_t size) {
    auto* p = static_cast<char*>(data);
    while (size) {
        const int n = recv(s, p, static_cast<int>(size), 0);
        if (n <= 0) return false;
        p += n;
        size -= static_cast<std::size_t>(n);
    }
    return true;
}

bool SendFrame(SOCKET s, Type type, const void* data, std::size_t size) {
    Header header;
    header.type = type;
    header.length = static_cast<std::uint32_t>(size);
    return SendAll(s, &header, sizeof header) && (size == 0 || SendAll(s, data, size));
}

struct Events {
    HANDLE changed;     // the connection may have changed
    HANDLE scanned;     // Windows has a new list of access points
    HANDLE scanFailed;  // a scan Android asked for failed
};

// WLAN AutoConfig's notifications: scans (complete, failed, the list refreshed by Windows' own
// scans), otherwise connected, disconnected, signal, interface added or removed.
void WINAPI OnNotification(PWLAN_NOTIFICATION_DATA data, PVOID context) {
    const auto* events = static_cast<const Events*>(context);
    if (data && data->NotificationSource == WLAN_NOTIFICATION_SOURCE_ACM) {
        switch (data->NotificationCode) {
        case wlan_notification_acm_scan_complete:
        case wlan_notification_acm_scan_list_refresh: SetEvent(events->scanned); return;
        case wlan_notification_acm_scan_fail: SetEvent(events->scanFailed); return;
        default: break;
        }
    }
    SetEvent(events->changed);
}

// Android's requests: a scan. The read ends when Android goes away or the host stops (Guest::Serve
// shuts the socket down).
void ReadRequests(SOCKET host, HANDLE scanRequested, HANDLE closed) {
    Header header;
    while (RecvAll(host, &header, sizeof header) && header.magic == kMagic && header.version == kVersion && header.length == 0)
        if (header.type == kScanRequest) SetEvent(scanRequested);
    SetEvent(closed);
}

void RunSession(std::uintptr_t socket, std::stop_token) {
    const SOCKET host = static_cast<SOCKET>(socket);
    // Set at the start: the connection and the list Windows already has go at once.
    const KernelHandle changed(CreateEventW(nullptr, FALSE, TRUE, nullptr));
    const KernelHandle scanned(CreateEventW(nullptr, FALSE, TRUE, nullptr));
    const KernelHandle scanFailed(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    const KernelHandle scanRequested(CreateEventW(nullptr, FALSE, FALSE, nullptr));
    const KernelHandle closed(CreateEventW(nullptr, TRUE, FALSE, nullptr));
    if (!changed || !scanned || !scanFailed || !scanRequested || !closed) return;
    std::jthread reader([host, requested = scanRequested.get(), event = closed.get()] { ReadRequests(host, requested, event); });

    HANDLE wlan = nullptr;
    DWORD version = 0;
    if (WlanOpenHandle(2, nullptr, &version, &wlan) != ERROR_SUCCESS) wlan = nullptr;
    Events events{changed.get(), scanned.get(), scanFailed.get()};  // outlives the callbacks: WlanCloseHandle waits for them
    if (wlan)
        (void)WlanRegisterNotification(wlan, WLAN_NOTIFICATION_SOURCE_ACM | WLAN_NOTIFICATION_SOURCE_MSM, TRUE, OnNotification, &events,
                                       nullptr, nullptr);
    Connection last;
    bool sent = false;
    const HANDLE waits[] = {closed.get(), changed.get(), scanned.get(), scanFailed.get(), scanRequested.get()};
    for (bool ok = true; ok;) {
        switch (WaitForMultipleObjects(static_cast<DWORD>(std::size(waits)), waits, FALSE, INFINITE)) {
        case WAIT_OBJECT_0 + 1: {
            const Connection now = CurrentConnection(wlan).value_or(WiredConnection());
            if (sent && !Changed(now, last)) break;
            ok = SendFrame(host, kConnection, &now, sizeof now);
            last = now;
            sent = true;
            break;
        }
        case WAIT_OBJECT_0 + 2: {
            const std::vector<std::uint8_t> payload = ScanPayload(wlan);
            ok = SendFrame(host, kScan, payload.data(), payload.size());
            break;
        }
        case WAIT_OBJECT_0 + 3: ok = SendFrame(host, kScanFailed, nullptr, 0); break;
        case WAIT_OBJECT_0 + 4:
            // Without a Wi-Fi interface the list (VirtWifi) is the answer; interfaces that all
            // refuse (radio off) fail the scan. Otherwise WLAN AutoConfig reports how it ended.
            switch (StartScan(wlan)) {
            case ScanStart::NoInterface: SetEvent(scanned.get()); break;
            case ScanStart::Refused: SetEvent(scanFailed.get()); break;
            case ScanStart::Started: break;
            }
            break;
        default: ok = false; break;
        }
    }
    if (wlan) {
        (void)WlanRegisterNotification(wlan, WLAN_NOTIFICATION_SOURCE_NONE, TRUE, nullptr, nullptr, nullptr, nullptr);
        WlanCloseHandle(wlan, nullptr);
    }
    shutdown(host, SD_BOTH);
    reader.join();
}

}  // namespace

void RunBridge(std::stop_token stop) { Guest::Serve(kPort, "Android Wi-Fi service", RunSession, stop); }

}  // namespace WN::Wifi
