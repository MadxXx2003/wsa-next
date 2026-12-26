// WSA-Next © 2026 Marek Wesołowski
// Portable NCI 1.0 packet helpers for the virtual NFC controller.
// This header deliberately has no Android dependencies so the packet contract can be tested
// on the Windows CI runner before it is wired into the Android HIDL HAL.
#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace WN::Nfc::Nci {

inline constexpr std::uint8_t kMessageData = 0x00;
inline constexpr std::uint8_t kMessageCommand = 0x20;
inline constexpr std::uint8_t kMessageResponse = 0x40;
inline constexpr std::uint8_t kMessageNotification = 0x60;
inline constexpr std::uint8_t kCoreGroup = 0x00;
inline constexpr std::uint8_t kRfGroup = 0x01;
inline constexpr std::uint8_t kCoreReset = 0x00;
inline constexpr std::uint8_t kCoreInit = 0x01;
inline constexpr std::uint8_t kCoreConnCredits = 0x06;
inline constexpr std::uint8_t kRfDiscoverMap = 0x00;
inline constexpr std::uint8_t kRfDiscover = 0x03;
inline constexpr std::uint8_t kRfDiscoverSelect = 0x04;
inline constexpr std::uint8_t kRfIntfActivated = 0x05;
inline constexpr std::uint8_t kRfDeactivate = 0x06;
inline constexpr std::uint8_t kProtocolIsoDep = 0x04;
inline constexpr std::uint8_t kRfInterfaceIsoDep = 0x02;
inline constexpr std::uint8_t kRfTechModePollA = 0x00;
inline constexpr std::uint8_t kDiscoverNtfLast = 0x00;
inline constexpr std::uint8_t kDiscoverNtfLastAbort = 0x01;
inline constexpr std::uint8_t kDiscoverNtfMore = 0x02;
inline constexpr std::uint8_t kMaxControlPayload = 0xFF;
inline constexpr std::uint8_t kMaxDataPacketPayload = 0xF0;
inline constexpr std::size_t kMaxReassembledApdu = 65535;

struct PacketView {
    std::uint8_t messageType{};
    bool moreFragments{};
    std::uint8_t groupOrConnection{};
    std::uint8_t opcode{};
    std::span<const std::uint8_t> payload;
};

// RF_DISCOVER_SELECT_CMD explicitly chooses both the discovered endpoint and
// the RF interface. The host's choice is not constrained by RF_DISCOVER_MAP.
inline constexpr std::uint8_t kPcscDiscoveryId = 0x01;
inline constexpr std::uint8_t kDecoyDiscoveryId = 0x02;
inline constexpr std::array<std::uint8_t, 4> kDecoyNfcid1{0x04, 0x11, 0x22, 0x33};
inline constexpr std::array<std::uint8_t, 4> kPcscNfcid1{0x04, 0x55, 0x66, 0x77};

inline bool IsIsoDepPollSelection(std::span<const std::uint8_t> payload,
                                  std::uint8_t discoveryId) noexcept {
    return payload.size() == 3 && payload[0] == discoveryId &&
           payload[1] == kProtocolIsoDep && payload[2] == kRfInterfaceIsoDep;
}
inline bool IsIsoDepPollSelection(std::span<const std::uint8_t> payload) noexcept {
    return payload.size() == 3 &&
           (payload[0] == kDecoyDiscoveryId || payload[0] == kPcscDiscoveryId) &&
           payload[1] == kProtocolIsoDep && payload[2] == kRfInterfaceIsoDep;
}

inline bool Parse(std::span<const std::uint8_t> bytes, PacketView& packet) noexcept {
    if (bytes.size() < 3 || bytes.size() != 3u + bytes[2]) return false;
    const auto mt = static_cast<std::uint8_t>(bytes[0] & 0xE0);
    if (mt != kMessageData && mt != kMessageCommand) return false;
    // Octet 1 of an NCI DATA packet is RFU and the DH must transmit it as zero.
    if (mt == kMessageData && bytes[1] != 0x00) return false;
    packet.messageType = mt;
    packet.moreFragments = (bytes[0] & 0x10) != 0;
    packet.groupOrConnection = static_cast<std::uint8_t>(bytes[0] & 0x0F);
    packet.opcode = mt == kMessageCommand ? static_cast<std::uint8_t>(bytes[1] & 0x3F) : 0;
    packet.payload = bytes.subspan(3);
    return true;
}

enum class ReassemblyResult {
    Incomplete,
    Complete,
    TooLarge,
    InvalidPacket,
};

// Reassembles NCI data packets into one ISO-DEP APDU. The limit matches the
// HAL's advertised maxIsoDepTransceiveLength and prevents unbounded accumulation.
class DataReassembler {
public:
    ReassemblyResult Append(const PacketView& packet, std::vector<std::uint8_t>& complete) {
        complete.clear();
        if (packet.messageType != kMessageData) {
            Reset();
            return ReassemblyResult::InvalidPacket;
        }

        if (m_inProgress && packet.groupOrConnection != m_connectionId) {
            Reset();
            return ReassemblyResult::InvalidPacket;
        }
        if (packet.payload.size() > kMaxReassembledApdu - m_pending.size()) {
            Reset();
            return ReassemblyResult::TooLarge;
        }

        if (!m_inProgress && packet.moreFragments) {
            m_connectionId = packet.groupOrConnection;
            m_inProgress = true;
        }
        m_pending.insert(m_pending.end(), packet.payload.begin(), packet.payload.end());
        if (packet.moreFragments) return ReassemblyResult::Incomplete;

        complete.swap(m_pending);
        m_inProgress = false;
        return ReassemblyResult::Complete;
    }

    void Reset() noexcept {
        m_pending.clear();
        m_inProgress = false;
        m_connectionId = 0;
    }
    [[nodiscard]] std::size_t buffered() const noexcept { return m_pending.size(); }

private:
    std::vector<std::uint8_t> m_pending;
    std::uint8_t m_connectionId = 0;
    bool m_inProgress = false;
};

inline std::vector<std::uint8_t> Control(std::uint8_t messageType, std::uint8_t group,
                                         std::uint8_t opcode,
                                         std::span<const std::uint8_t> payload = {}) {
    if ((messageType != kMessageResponse && messageType != kMessageNotification) ||
        group > 0x0F || opcode > 0x3F || payload.size() > 255) return {};
    std::vector<std::uint8_t> packet;
    packet.reserve(3 + payload.size());
    packet.push_back(static_cast<std::uint8_t>(messageType | group));
    packet.push_back(opcode);
    packet.push_back(static_cast<std::uint8_t>(payload.size()));
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

inline std::vector<std::uint8_t> CoreResetResponse(std::uint8_t configStatus = 0x00) {
    // NCI 1.0: status, NCI version, configuration status.
    const std::array<std::uint8_t, 3> payload{0x00, 0x10, configStatus};
    return Control(kMessageResponse, kCoreGroup, kCoreReset, payload);
}

inline std::vector<std::uint8_t> CoreInitResponse() {
    // NCI 1.0 CORE_INIT_RSP has a fixed four-byte manufacturer-specific
    // information field (it is not a length-prefixed variable field). With one
    // advertised RF interface, the complete payload is 18 bytes.
    constexpr std::array<std::uint8_t, 18> payload{
        0x00,                         // status
        0x00, 0x00, 0x00, 0x00,       // NFCC features (no optional features)
        0x01,                         // number of supported RF interfaces
        kRfInterfaceIsoDep,           // ISO-DEP
        0x01,                         // maximum logical connections
        0x00, 0x00,                   // no listen-mode routing table
        kMaxControlPayload,           // maximum control packet payload
        0xFF, 0xFF,                   // maximum size for large parameters
        0x00,                         // manufacturer ID unavailable
        0x00, 0x00, 0x00, 0x00        // fixed manufacturer-specific information
    };
    return Control(kMessageResponse, kCoreGroup, kCoreInit, payload);
}

inline std::vector<std::uint8_t> StatusResponse(std::uint8_t group, std::uint8_t opcode,
                                                 std::uint8_t status = 0) {
    const std::array<std::uint8_t, 1> payload{status};
    return Control(kMessageResponse, group, opcode, payload);
}

inline std::vector<std::uint8_t> ConnectionCreditsNotification(
    std::uint8_t connectionId, std::uint8_t credits) {
    if (connectionId > 0x0F) return {};
    const std::array<std::uint8_t, 3> payload{0x01, connectionId, credits};
    return Control(kMessageNotification, kCoreGroup, kCoreConnCredits, payload);
}

inline std::vector<std::uint8_t> TypeADiscoveryNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak,
    std::uint8_t notificationType) {
    if (discoveryId == 0 || nfcid1.empty() || nfcid1.size() > 10 || (sak & 0x20) == 0) return {};
    const auto techParamsLength = static_cast<std::uint8_t>(5 + nfcid1.size());
    std::vector<std::uint8_t> payload{
        discoveryId, kProtocolIsoDep, kRfTechModePollA, techParamsLength,
        atqa[0], atqa[1], static_cast<std::uint8_t>(nfcid1.size())
    };
    payload.insert(payload.end(), nfcid1.begin(), nfcid1.end());
    payload.push_back(0x01);
    payload.push_back(sak);
    payload.push_back(notificationType);
    return Control(kMessageNotification, kRfGroup, kRfDiscover, payload);
}

inline std::vector<std::uint8_t> TypeADiscoveryNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> nfcid1,
    std::uint8_t notificationType) {
    constexpr std::array<std::uint8_t, 2> defaultAtqa{0x04, 0x00};
    return TypeADiscoveryNotificationForTarget(discoveryId, nfcid1, defaultAtqa, 0x20,
                                                notificationType);
}

inline std::array<std::vector<std::uint8_t>, 2> TypeASingleDiscoveryNotificationSequenceForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> uid,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak) {
    return {
        TypeADiscoveryNotificationForTarget(discoveryId, uid, atqa, sak, kDiscoverNtfMore),
        TypeADiscoveryNotificationForTarget(discoveryId, uid, atqa, sak, kDiscoverNtfLast)
    };
}

inline std::vector<std::uint8_t> TypeADiscoveryNotificationForProtocol(
    std::uint8_t protocol, std::uint8_t notificationType) {
    if (protocol != kProtocolIsoDep) return {};
    return TypeADiscoveryNotificationForTarget(
        kPcscDiscoveryId, kPcscNfcid1, notificationType);
}

inline std::vector<std::uint8_t> TypeADiscoveryNotification(
    std::uint8_t notificationType = kDiscoverNtfLast) {
    return TypeADiscoveryNotificationForTarget(
        kPcscDiscoveryId, kPcscNfcid1, notificationType);
}

// Default single-target mode retains the original two-notification NFA
// discovery handshake (MORE followed by LAST for the same endpoint).
inline std::array<std::vector<std::uint8_t>, 2> TypeASingleDiscoveryNotificationSequence() {
    return {
        TypeADiscoveryNotificationForTarget(
            kPcscDiscoveryId, kPcscNfcid1, kDiscoverNtfMore),
        TypeADiscoveryNotificationForTarget(
            kPcscDiscoveryId, kPcscNfcid1, kDiscoverNtfLast)
    };
}

// Opt-in experiment: two distinct NFC-A ISO-DEP endpoints, MORE then LAST.
inline std::array<std::vector<std::uint8_t>, 2> TypeADiscoveryNotificationSequence() {
    return {
        TypeADiscoveryNotificationForTarget(
            kPcscDiscoveryId, kPcscNfcid1, kDiscoverNtfMore),
        TypeADiscoveryNotificationForTarget(
            kDecoyDiscoveryId, kDecoyNfcid1, kDiscoverNtfLast)
    };
}

// Extract the historical-byte field from a PC/SC ATR. ATR interface-byte
// presence is described by the Y bits in T0/TDx; K (the low nibble of T0)
// gives the historical-byte count. TCK is required when a non-T=0 protocol
// is announced by a TD byte.
inline bool ExtractAtrHistoricalBytes(std::span<const std::uint8_t> atr,
                                     std::vector<std::uint8_t>& historicalBytes) {
    historicalBytes.clear();
    if (atr.size() < 2 || (atr[0] != 0x3B && atr[0] != 0x3F)) return false;

    std::size_t offset = 2;
    std::uint8_t y = static_cast<std::uint8_t>(atr[1] >> 4);
    const std::size_t historicalLength = atr[1] & 0x0F;
    bool tckRequired = false;
    for (std::size_t group = 0; y != 0; ++group) {
        if (group >= 16) return false;
        constexpr std::array<std::uint8_t, 3> kInterfaceByteMasks{0x01, 0x02, 0x04};
        for (const std::uint8_t mask : kInterfaceByteMasks) {
            if ((y & mask) != 0) {
                if (offset >= atr.size()) return false;
                ++offset;
            }
        }
        if ((y & 0x08) != 0) {
            if (offset >= atr.size()) return false;
            const std::uint8_t td = atr[offset++];
            if ((td & 0x0F) != 0) tckRequired = true;
            y = static_cast<std::uint8_t>(td >> 4);
        } else {
            y = 0;
        }
    }

    if (historicalLength > atr.size() - offset) return false;
    historicalBytes.assign(atr.begin() + static_cast<std::ptrdiff_t>(offset),
                           atr.begin() + static_cast<std::ptrdiff_t>(offset + historicalLength));
    offset += historicalLength;

    if (tckRequired) {
        if (offset >= atr.size()) {
            historicalBytes.clear();
            return false;
        }
        std::uint8_t checksum = 0;
        for (std::size_t i = 1; i <= offset; ++i) checksum ^= atr[i];
        if (checksum != 0) {
            historicalBytes.clear();
            return false;
        }
        ++offset;
    }
    if (offset != atr.size()) {
        historicalBytes.clear();
        return false;
    }
    return true;
}

inline std::vector<std::uint8_t> TypeAActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak,
    std::span<const std::uint8_t> historicalBytes = {}) {
    // NCI carries the RATS response parameters starting at T0; ATS TL is not
    // included. These fixed ATS bytes describe FSCI=5, all three interface
    // bytes, 106..848 kbit/s capability, FWI=8/SFGI=1, and CID support.
    constexpr std::size_t kAtsResponseFixedLength = 4;  // T0, TA, TB, TC
    if (discoveryId == 0 || nfcid1.empty() || nfcid1.size() > 10 ||
        historicalBytes.size() > 15) return {};
    const auto atsResponseLength =
        static_cast<std::uint8_t>(kAtsResponseFixedLength + historicalBytes.size());
    const auto activationParametersLength =
        static_cast<std::uint8_t>(1 + atsResponseLength);

    std::vector<std::uint8_t> payload{
        discoveryId,
        kRfInterfaceIsoDep,
        kProtocolIsoDep,
        kRfTechModePollA,
        kMaxDataPacketPayload,
        0x01,                         // initial credits
        static_cast<std::uint8_t>(5 + nfcid1.size()),
        atqa[0], atqa[1],             // actual SENS_RES (ATQA)
        static_cast<std::uint8_t>(nfcid1.size())
    };
    payload.insert(payload.end(), nfcid1.begin(), nfcid1.end());
    payload.push_back(0x01);         // SEL_RES length
    payload.push_back(sak);          // actual SEL_RES (SAK)
    payload.push_back(0x00);         // data exchange RF technology/mode: NFC-A poll
    payload.push_back(0x00);         // TX bit rate: 106 kbit/s
    payload.push_back(0x00);         // RX bit rate: 106 kbit/s
    payload.push_back(activationParametersLength);
    payload.push_back(atsResponseLength);
    payload.push_back(0x75);         // T0: FSCI=5, TA/TB/TC present
    payload.push_back(0x77);         // TA(1)
    payload.push_back(0x81);         // TB(1): FWI=8, SFGI=1
    payload.push_back(0x02);         // TC(1): CID supported, NAD not supported
    payload.insert(payload.end(), historicalBytes.begin(), historicalBytes.end());
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> TypeAActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t> historicalBytes = {}) {
    constexpr std::array<std::uint8_t, 2> defaultAtqa{0x04, 0x00};
    return TypeAActivatedNotificationForTarget(discoveryId, nfcid1, defaultAtqa, 0x20,
                                                historicalBytes);
}

inline std::vector<std::uint8_t> TypeAActivatedNotification(
    std::span<const std::uint8_t> historicalBytes = {}) {
    return TypeAActivatedNotificationForTarget(
        kPcscDiscoveryId, kPcscNfcid1, historicalBytes);
}

inline std::vector<std::uint8_t> DeactivationNotification(std::uint8_t type,
                                                            std::uint8_t reason) {
    const std::array<std::uint8_t, 2> payload{type, reason};
    return Control(kMessageNotification, kRfGroup, kRfDeactivate, payload);
}

inline std::vector<std::uint8_t> DataPacket(std::span<const std::uint8_t> payload,
                                            std::uint8_t connectionId = 0,
                                            bool moreFragments = false) {
    if (connectionId > 0x0F || payload.size() > 255) return {};
    std::vector<std::uint8_t> packet;
    packet.reserve(3 + payload.size());
    packet.push_back(static_cast<std::uint8_t>(kMessageData |
        (moreFragments ? 0x10 : 0x00) | connectionId));
    packet.push_back(0x00);
    packet.push_back(static_cast<std::uint8_t>(payload.size()));
    packet.insert(packet.end(), payload.begin(), payload.end());
    return packet;
}

inline std::vector<std::vector<std::uint8_t>> FragmentData(
    std::span<const std::uint8_t> payload, std::uint8_t connectionId = 0) {
    if (connectionId > 0x0F) return {};
    std::vector<std::vector<std::uint8_t>> packets;
    if (payload.empty()) {
        packets.push_back(DataPacket(payload, connectionId, false));
        return packets;
    }
    for (std::size_t offset = 0; offset < payload.size();) {
        const std::size_t count = std::min<std::size_t>(
            kMaxDataPacketPayload, payload.size() - offset);
        const bool more = offset + count < payload.size();
        packets.push_back(DataPacket(payload.subspan(offset, count), connectionId, more));
        offset += count;
    }
    return packets;
}

}  // namespace WN::Nfc::Nci
