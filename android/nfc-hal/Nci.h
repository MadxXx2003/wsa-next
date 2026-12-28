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
#include <utility>

namespace WN::Nfc::Nci {

inline constexpr std::uint8_t kStatusOk = 0x00;
inline constexpr std::uint8_t kStatusRejected = 0x01;
inline constexpr std::uint8_t kStatusMessageCorrupted = 0x02;
inline constexpr std::uint8_t kStatusFailed = 0x03;
inline constexpr std::uint8_t kStatusNotInitialized = 0x04;
inline constexpr std::uint8_t kStatusRfFrameCorrupted = 0x02;
inline constexpr std::uint8_t kStatusSyntaxError = 0x05;
inline constexpr std::uint8_t kStatusSemanticError = 0x06;
inline constexpr std::uint8_t kStatusUnknownGid = 0x07;
inline constexpr std::uint8_t kStatusUnknownOid = 0x08;
inline constexpr std::uint8_t kStatusInvalidParam = 0x09;
inline constexpr std::uint8_t kStatusMessageSizeTooBig = 0x0A;
inline constexpr std::uint8_t kStatusDiscoveryAlreadyStarted = 0xA0;
inline constexpr std::uint8_t kStatusActivationFailed = 0xA1;
inline constexpr std::uint8_t kStatusRfTransmissionError = 0xB0;
inline constexpr std::uint8_t kStatusRfProtocolError = 0xB1;
inline constexpr std::uint8_t kStatusRfTimeoutError = 0xB2;

inline constexpr std::uint8_t kMessageData = 0x00;
inline constexpr std::uint8_t kMessageCommand = 0x20;
inline constexpr std::uint8_t kMessageResponse = 0x40;
inline constexpr std::uint8_t kMessageNotification = 0x60;
inline constexpr std::uint8_t kCoreGroup = 0x00;
inline constexpr std::uint8_t kRfGroup = 0x01;
inline constexpr std::uint8_t kCoreReset = 0x00;
inline constexpr std::uint8_t kCoreInit = 0x01;
inline constexpr std::uint8_t kCoreConnCredits = 0x06;
inline constexpr std::uint8_t kCoreGenericError = 0x07;
inline constexpr std::uint8_t kCoreInterfaceError = 0x08;
inline constexpr std::uint8_t kRfDiscoverMap = 0x00;
inline constexpr std::uint8_t kRfDiscover = 0x03;
inline constexpr std::uint8_t kRfDiscoverSelect = 0x04;
inline constexpr std::uint8_t kRfIntfActivated = 0x05;
inline constexpr std::uint8_t kRfDeactivate = 0x06;
inline constexpr std::uint8_t kRfT3tPolling = 0x08;
inline constexpr std::uint8_t kProtocolUndetermined = 0x00;
inline constexpr std::uint8_t kProtocolType1Tag = 0x01;
inline constexpr std::uint8_t kProtocolType2Tag = 0x02;
inline constexpr std::uint8_t kProtocolType3Tag = 0x03;
inline constexpr std::uint8_t kProtocolIsoDep = 0x04;
inline constexpr std::uint8_t kProtocolNfcDep = 0x05;
inline constexpr std::uint8_t kProtocolMifare = 0x80;
inline constexpr std::uint8_t kRfInterfaceFrame = 0x01;
inline constexpr std::uint8_t kRfInterfaceIsoDep = 0x02;
inline constexpr std::uint8_t kRfInterfaceNfcDep = 0x03;
// Sleep and Sleep_AF retain the target in the controller's sleeping inventory.
// Idle and Discovery release the active target and require a fresh RF inventory.
inline bool RetainsTargetAfterDeactivation(std::uint8_t deactivationType) noexcept {
    return deactivationType == 0x01 || deactivationType == 0x02;
}

inline bool IsPollDeactivationSupported(std::uint8_t deactivationType,
                                        std::uint8_t protocol,
                                        std::uint8_t rfInterface) noexcept {
    if (deactivationType == 0x00 || deactivationType == 0x03) return true;
    if (deactivationType == 0x01) {
        return (rfInterface == kRfInterfaceIsoDep && protocol == kProtocolIsoDep) ||
               (rfInterface == kRfInterfaceFrame &&
                (protocol == kProtocolType2Tag || protocol == kProtocolType3Tag ||
                 protocol == kProtocolUndetermined));
    }
    if (deactivationType == 0x02)
        return rfInterface == kRfInterfaceNfcDep && protocol == kProtocolNfcDep;
    return false;
}

inline constexpr std::uint8_t kRfTechModePollA = 0x00;
inline constexpr std::uint8_t kRfTechModePollB = 0x01;
inline constexpr std::uint8_t kRfTechModePollF = 0x02;
inline constexpr std::uint8_t kDiscoverNtfLast = 0x00;
inline constexpr std::uint8_t kDiscoverNtfLastAbort = 0x01;
inline constexpr std::uint8_t kDiscoverNtfMore = 0x02;
inline constexpr std::uint8_t kMaxControlPayload = 0xFF;
inline constexpr std::uint8_t kMaxDataPacketPayload = 0xF0;
inline constexpr std::size_t kMaxReassembledApdu = 65535;

struct RfProtocolMapping {
    std::uint8_t protocol = 0;
    std::uint8_t modeFlags = 0;
    std::uint8_t interface = 0;
};

// RF_DISCOVER_MAP_CMD is a sequence of (protocol, technology mode, RF interface)
// triples. Validate the complete table before replacing live state.
inline constexpr std::uint8_t kRfMapModePoll = 0x01;
inline constexpr std::uint8_t kRfMapModeListen = 0x02;

// RF_DISCOVER_MAP_CMD entries are (protocol, mode flags, RF interface).
// Mode is a POLL/LISTEN bitmask, not an RF technology/mode value.
inline bool ParseRfProtocolMappings(std::span<const std::uint8_t> payload,
                                    std::vector<RfProtocolMapping>& mappings) {
    mappings.clear();
    if (payload.empty()) return false;
    const std::size_t count = payload[0];
    if (count > 32 || payload.size() != 1 + count * 3) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto offset = 1 + i * 3;
        const RfProtocolMapping entry{payload[offset], payload[offset + 1], payload[offset + 2]};
        if (entry.modeFlags == 0 || (entry.modeFlags & ~0x03u) != 0 ||
            (entry.interface != kRfInterfaceFrame &&
             entry.interface != kRfInterfaceIsoDep &&
             entry.interface != kRfInterfaceNfcDep))
            return false; // Interface must have been advertised in CORE_INIT_RSP.
        const bool knownProtocol = entry.protocol == kProtocolUndetermined ||
            entry.protocol == kProtocolType1Tag ||
            entry.protocol == kProtocolType2Tag || entry.protocol == kProtocolType3Tag ||
            entry.protocol == kProtocolIsoDep || entry.protocol == kProtocolNfcDep ||
            entry.protocol == kProtocolMifare;
        if (!knownProtocol ||
            (entry.protocol == kProtocolIsoDep && entry.interface != kRfInterfaceIsoDep) ||
            (entry.protocol == kProtocolNfcDep && entry.interface != kRfInterfaceNfcDep) ||
            (entry.protocol != kProtocolIsoDep && entry.protocol != kProtocolNfcDep &&
             entry.interface != kRfInterfaceFrame))
            return false;
        for (const auto& previous : mappings) {
            if (previous.protocol == entry.protocol) return false;
        }
        mappings.push_back(entry);
    }
    return true;
}

// NCI defaults every protocol/mode not explicitly mapped to the Frame interface.
inline std::uint8_t GetRfInterfaceForProtocol(
    std::span<const RfProtocolMapping> mappings, std::uint8_t protocol,
    bool pollMode) noexcept {
    const std::uint8_t requiredMode = pollMode ? kRfMapModePoll : kRfMapModeListen;
    for (const auto& entry : mappings) {
        if (entry.protocol == protocol && (entry.modeFlags & requiredMode) != 0)
            return entry.interface;
    }
    return kRfInterfaceFrame;
}

struct RfDiscoveryConfiguration {
    std::uint8_t technologyMode = 0;
    std::uint8_t frequency = 1;
};

inline constexpr std::uint8_t kRfTechModePollActive = 0x03;

// NCI 1.0 RF_DISCOVER_CMD carries standard and proprietary technology/mode
// values, including listen modes. Validate the complete NCI command here, but
// retain valid modes that this PN532 reader cannot execute: BuildPn532PollProfile
// deliberately translates only passive A/B/F polling and leaves the other
// valid modes unserviced. Rejecting the whole command would prevent Android's
// normal NFC Forum profile (poll plus listen) from starting at all.
inline bool IsValidRfDiscoveryTechnologyMode(std::uint8_t mode) noexcept {
    return mode == kRfTechModePollA || mode == kRfTechModePollB ||
           mode == kRfTechModePollF || mode == kRfTechModePollActive ||
           mode == 0x06 ||                         // NFC-V passive poll
           (mode >= 0x70 && mode <= 0x7F) ||      // Proprietary poll
           (mode >= 0x80 && mode <= 0x83) ||      // NFC-A/B/F and active listen
           (mode >= 0xF0 && mode <= 0xFF);        // Proprietary listen
}

inline bool ParseRfDiscoveryConfigurations(
    std::span<const std::uint8_t> payload,
    std::vector<RfDiscoveryConfiguration>& configurations) {
    configurations.clear();
    if (payload.empty()) return false;
    const std::size_t count = payload[0];
    if (count > 16 || payload.size() != 1 + count * 2) return false;
    for (std::size_t i = 0; i < count; ++i) {
        const auto mode = payload[1 + i * 2];
        const auto frequency = payload[2 + i * 2];
        if (!IsValidRfDiscoveryTechnologyMode(mode) ||
            frequency < 0x01 || frequency > 0x0A)
            return false;
        for (const auto& previous : configurations)
            if (previous.technologyMode == mode) return false;
        configurations.push_back({mode, frequency});
    }
    return true;
}

// Convert NCI passive technology requests into PN532 InAutoPoll type bytes.
// Type-specific and generic poll records remain distinguishable in the returned
// inventory; no technology is inferred from a synthetic UID or protocol label.
inline std::vector<std::pair<std::uint8_t, std::uint8_t>> BuildPn532PollProfile(
    std::span<const RfDiscoveryConfiguration> configurations,
    std::uint8_t fBitRate = 0x01) {
    if (fBitRate != 0x01 && fBitRate != 0x02) return {};
    std::vector<std::pair<std::uint8_t, std::uint8_t>> profile;
    auto append = [&profile](std::uint8_t type, std::uint8_t frequency) {
        for (auto& item : profile) {
            if (item.first == type) {
                item.second = std::min(item.second, frequency);
                return;
            }
        }
        profile.emplace_back(type, frequency);
    };
    for (const auto& config : configurations) {
        switch (config.technologyMode) {
        case kRfTechModePollA:
            // Try explicit ISO14443-4A first so PN532 performs RATS and
            // returns a genuine ATS for NCI ISO-DEP activation. If the target
            // is not ISO-DEP, continue with generic Type-A and Jewel polling.
            append(0x20, config.frequency); // ISO14443-4A; includes RATS/ATS.
            append(0x00, config.frequency); // Generic passive 106 kbps A.
            append(0x04, config.frequency); // Innovision Jewel / Type 1.
            break;
        case kRfTechModePollB:
            append(0x03, config.frequency); // Generic passive 106 kbps B.
            append(0x23, config.frequency); // ISO14443-4B.
            break;
        case kRfTechModePollF:
            // NCI 1.0 PF_BIT_RATE selects one NFC-F rate for a discovery run.
            // PN532 AutoPoll returns the resolved 0x11/0x12 target type.
            append(fBitRate == 0x01 ? 0x01 : 0x02, config.frequency);
            break;
        default:
            break; // Valid NCI modes outside passive A/B/F are not serviced here.
        }
    }
    return profile;
}

struct T3tPollingParameters {
    std::uint16_t systemCode = 0xFFFF;
    std::uint8_t requestCode = 0x00;
    std::uint8_t timeSlotNumber = 0x00;
};

// NCI 1.0 defines this payload as the four SENSF_REQ parameter octets.
// Preserve the bytes exactly; their detailed semantics belong to the NFC-F RF layer.
inline bool ParseT3tPollingParameters(std::span<const std::uint8_t> payload,
                                      T3tPollingParameters& parameters) noexcept {
    if (payload.size() != 4) return false;
    parameters.systemCode = static_cast<std::uint16_t>(
        (static_cast<std::uint16_t>(payload[0]) << 8) | payload[1]);
    parameters.requestCode = payload[2];
    parameters.timeSlotNumber = payload[3];
    return true;
}

struct NativeTarget {
    std::uint8_t targetNumber = 0;  // PN532 Tg value, used for InDataExchange.
    std::uint8_t pollType = 0;      // InAutoPoll resolved target type; zero for legacy records.
    std::vector<std::uint8_t> rawData; // Original AutoPollTargetData, retained for HAL policy.
    std::vector<std::uint8_t> uid;
    std::array<std::uint8_t, 2> atqa{};
    std::uint8_t sak = 0;
    std::vector<std::uint8_t> ats;
};

inline std::uint8_t BuildPn532SleepingTargetMask(
    std::span<const NativeTarget> advertisedTargets,
    std::uint8_t pn532ActiveTarget) noexcept {
    std::uint8_t mask = 0;
    for (std::size_t index = 0; index < advertisedTargets.size() && index < 8; ++index) {
        if (advertisedTargets[index].targetNumber != pn532ActiveTarget)
            mask |= static_cast<std::uint8_t>(1u << index);
    }
    return mask;
}

struct PacketView {
    std::uint8_t messageType{};
    bool moreFragments{};
    std::uint8_t groupOrConnection{};
    std::uint8_t opcode{};
    std::span<const std::uint8_t> payload;
};

// NCI discovery IDs are assigned per completed PN532 inventory batch.
// The PN532 can initialize at most two targets (Tg 1 and Tg 2).
inline constexpr std::size_t kMaxPn532Targets = 2;

inline bool IsIsoDepPollSelection(std::span<const std::uint8_t> payload,
                                  std::uint8_t discoveryId) noexcept {
    return discoveryId != 0 && payload.size() == 3 && payload[0] == discoveryId &&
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

inline std::vector<std::uint8_t> T3tPollingNotification(
    std::span<const std::uint8_t> pn532Response) {
    std::vector<std::uint8_t> payload;
    if ((pn532Response.size() == 18 || pn532Response.size() == 20) &&
        pn532Response[0] == pn532Response.size() && pn532Response[1] == 0x01) {
        payload = {kStatusOk, 0x01,
                   static_cast<std::uint8_t>(pn532Response.size() - 2)};
        payload.insert(payload.end(), pn532Response.begin() + 2, pn532Response.end());
    } else {
        // NCI 1.0 specifies STATUS_FAILED with no additional payload fields
        // when no valid SENSF_RES is received.
        payload = {kStatusFailed};
    }
    return Control(kMessageNotification, kRfGroup, kRfT3tPolling, payload);
}

inline std::vector<std::uint8_t> CoreResetResponse(std::uint8_t configStatus = 0x00) {
    // NCI 1.0: status, NCI version, configuration status.
    const std::array<std::uint8_t, 3> payload{0x00, 0x10, configStatus};
    return Control(kMessageResponse, kCoreGroup, kCoreReset, payload);
}

inline std::vector<std::uint8_t> CoreInitResponse() {
    // Advertise only RF interfaces with an implemented data and lifecycle path.
    // NFC-DEP is deliberately omitted until ATR/PSL, DEP data exchange, LLCP,
    // and Sleep_AF are implemented end-to-end.
    constexpr std::array<std::uint8_t, 19> payload{
        0x00,                         // status
        0x01, 0x00, 0x00, 0x00,       // DH-only discovery configuration; frequency supported
        0x02,                         // supported RF interfaces
        kRfInterfaceFrame,            // Frame
        kRfInterfaceIsoDep,           // ISO-DEP
        0x00,                         // no dynamic logical connections
        0x00, 0x00,                   // no Listen Mode Routing support
        kMaxControlPayload,           // maximum control packet payload
        0x00, 0x00,                   // large-parameter segmentation not supported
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

inline std::vector<std::uint8_t> CoreGenericErrorNotification(std::uint8_t status) {
    const std::array<std::uint8_t, 1> payload{status};
    return Control(kMessageNotification, kCoreGroup, kCoreGenericError, payload);
}

inline std::vector<std::uint8_t> FrameDataPayload(
    std::span<const std::uint8_t> data, std::uint8_t status = 0x00) {
    std::vector<std::uint8_t> payload(data.begin(), data.end());
    payload.push_back(status);
    return payload;
}

inline std::vector<std::uint8_t> CoreInterfaceErrorNotification(
    std::uint8_t status, std::uint8_t connectionId = 0) {
    if (connectionId > 0x0F) return {};
    const std::array<std::uint8_t, 2> payload{status, connectionId};
    return Control(kMessageNotification, kCoreGroup, kCoreInterfaceError, payload);
}

inline std::vector<std::uint8_t> ConnectionCreditsNotification(
    std::uint8_t connectionId, std::uint8_t credits) {
    if (connectionId > 0x0F) return {};
    const std::array<std::uint8_t, 3> payload{0x01, connectionId, credits};
    return Control(kMessageNotification, kCoreGroup, kCoreConnCredits, payload);
}

inline bool IsValidNfcId1Length(std::size_t length) noexcept {
    return length == 4 || length == 7 || length == 10;
}

inline bool IsValidAtsResponseParameters(
    std::span<const std::uint8_t> atsResponseParameters) noexcept {
    // NCI permits an empty ATS response parameter field; do not fabricate ATS
    // bytes when the reader did not return them. Validate only bytes we have.
    if (atsResponseParameters.empty()) return true;
    if (atsResponseParameters.size() > 20) return false;

    // NCI carries the RATS response starting at T0 (the ISO 14443-4 TL byte
    // is represented by the NCI length octet). T0's high bits announce TA/TB/TC.
    const std::uint8_t t0 = atsResponseParameters[0];
    if ((t0 & 0x0F) > 8) return false; // FSCI is 0..8.
    std::size_t offset = 1;
    constexpr std::array<std::uint8_t, 3> kOptionalInterfaceByteMasks{0x10, 0x20, 0x40};
    for (const std::uint8_t mask : kOptionalInterfaceByteMasks) {
        if ((t0 & mask) != 0) {
            if (offset >= atsResponseParameters.size()) return false;
            ++offset;
        }
    }
    return offset <= atsResponseParameters.size();
}

inline bool IsTypeBFrameTarget(const NativeTarget& target) noexcept {
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    return target.pollType == 0x03 && target.targetNumber >= 1 &&
           target.targetNumber <= 2 && raw.size() == 14 &&
           raw[0] == target.targetNumber && raw[13] == 0x00;
}

inline bool IsNfcDepTarget(const NativeTarget& target) noexcept {
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    if (target.targetNumber < 1 || target.targetNumber > 2 || raw.empty() ||
        raw[0] != target.targetNumber) return false;
    if (target.pollType == 0x40) {
        return target.uid.size() == 4 && raw.size() == 9 &&
               raw[3] == target.sak && (target.sak & 0x40) != 0 &&
               raw[4] == 4 &&
               std::equal(target.uid.begin(), target.uid.end(), raw.begin() + 5);
    }
    if (target.pollType == 0x41 || target.pollType == 0x42) {
        return (raw.size() == 19 || raw.size() == 21) &&
               (raw[1] == 18 || raw[1] == 20) &&
               raw[2] == 0x01 &&
               raw.size() == static_cast<std::size_t>(1 + raw[1]);
    }
    return false;
}

inline bool IsType3FrameTarget(const NativeTarget& target) noexcept {
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    return (target.pollType == 0x11 || target.pollType == 0x12) &&
           target.targetNumber >= 1 && target.targetNumber <= 2 &&
           raw.size() >= 19 && raw[0] == target.targetNumber &&
           (raw[1] == 18 || raw[1] == 20) && raw[2] == 0x01 &&
           raw.size() == static_cast<std::size_t>(1 + raw[1]);
}

inline bool IsType1FrameTarget(const NativeTarget& target) noexcept {
    // PN532 AutoPoll Jewel records are Tg + SENS_RES + six-byte RID_RES.
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    return target.pollType == 0x04 && target.targetNumber >= 1 &&
           target.targetNumber <= 2 && raw.size() == 7 &&
           raw[0] == target.targetNumber;
}

inline bool IsType2FrameTarget(const NativeTarget& target) noexcept {
    // PN532 0x10 is the MIFARE-family poll result. A genuine NFC Forum T2T
    // endpoint is identified by the physical SAK value 0x00 and real NFCID1.
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    if (target.pollType != 0x10 || target.sak != 0x00 ||
        !IsValidNfcId1Length(target.uid.size()) ||
        target.targetNumber < 1 || target.targetNumber > 2 ||
        raw.size() != 5 + target.uid.size() || raw[0] != target.targetNumber ||
        raw[3] != 0x00 || raw[4] != target.uid.size())
        return false;
    return std::equal(target.uid.begin(), target.uid.end(), raw.begin() + 5);
}

inline bool IsMifareFrameTarget(const NativeTarget& target) noexcept {
    // MIFARE Classic/Plus-family Type-A targets use the PN532 0x10 record.
    // Keep ISO-DEP (SAK bit 0x20) and NFC-DEP (SAK bit 0x40) on separate paths.
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    return target.pollType == 0x10 && target.sak != 0x00 &&
           (target.sak & 0x60) == 0 &&
           IsValidNfcId1Length(target.uid.size()) &&
           target.targetNumber >= 1 && target.targetNumber <= 2 &&
           raw.size() == 5 + target.uid.size() &&
           raw[0] == target.targetNumber && raw[3] == target.sak &&
           raw[4] == target.uid.size() &&
           std::equal(target.uid.begin(), target.uid.end(), raw.begin() + 5);
}

inline bool IsIsoDepTarget(const NativeTarget& target) noexcept {
    if (target.targetNumber != 1 && target.targetNumber != 2) return false;
    const auto raw = std::span<const std::uint8_t>(target.rawData);
    // Generic Type-A AutoPoll can report a card as 0x10 even when its SAK
    // advertises ISO/IEC 14443-4. Do not use the AutoPoll result code alone
    // to classify the protocol: SAK bit 0x20 is the RF-level ISO-DEP signal.
    // 0x20 is the explicit ISO14443-4A AutoPoll result and remains supported.
    if (target.pollType == 0x10 || target.pollType == 0x20) {
        if (!IsValidNfcId1Length(target.uid.size()) || (target.sak & 0x20) == 0)
            return false;
        // Legacy v1/v2 inventories have normalized UID/SAK fields but no raw
        // record. Preserve compatibility with those records.
        if (raw.empty()) return true;
        const std::size_t baseLength = 5u + target.uid.size();
        if (raw.size() < baseLength || raw[0] != target.targetNumber ||
            raw[1] != target.atqa[0] || raw[2] != target.atqa[1] ||
            raw[3] != target.sak || raw[4] != target.uid.size() ||
            !std::equal(target.uid.begin(), target.uid.end(), raw.begin() + 5))
            return false;
        // ATS is optional for discovery classification. If present, however,
        // its TL byte must describe the complete retained ATS record.
        if (raw.size() == baseLength) return true;
        const std::size_t tl = raw[baseLength];
        return tl >= 2 && baseLength + tl == raw.size();
    }
    if (target.pollType == 0x03) {
        return raw.size() >= 14 && raw[0] == target.targetNumber &&
               raw[13] > 0 && raw.size() == 14u + raw[13];
    }
    if (target.pollType == 0x23) {
        return raw.size() >= 14 && raw[0] == target.targetNumber &&
               raw.size() == 14u + raw[13];
    }
    return false;
}

inline std::vector<std::uint8_t> TypeADiscoveryNotificationForProtocol(
    std::uint8_t discoveryId, std::uint8_t protocol,
    std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak,
    std::uint8_t notificationType) {
    if (discoveryId == 0 || !IsValidNfcId1Length(nfcid1.size()) ||
        notificationType > kDiscoverNtfMore) return {};
    if (protocol == kProtocolIsoDep && (sak & 0x20) == 0) return {};
    if (protocol != kProtocolIsoDep && protocol != kProtocolType2Tag &&
        protocol != kProtocolMifare && protocol != kProtocolNfcDep) return {};
    // NCI Poll-A parameters include the SEL_RES response-length octet
    // followed by SEL_RES itself: SENS_RES[2], NFCID1 length[1],
    // NFCID1[N], SEL_RES length[1], SEL_RES[1].
    const auto techParamsLength = static_cast<std::uint8_t>(5 + nfcid1.size());
    std::vector<std::uint8_t> payload{
        discoveryId, protocol, kRfTechModePollA, techParamsLength,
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
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak,
    std::uint8_t notificationType) {
    return TypeADiscoveryNotificationForProtocol(
        discoveryId, (sak & 0x20) != 0 ? kProtocolIsoDep :
            sak == 0x00 ? kProtocolType2Tag : kProtocolMifare,
        nfcid1, atqa, sak, notificationType);
}


inline std::vector<std::uint8_t> Type1DiscoveryNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t, 2> sensRes,
    std::uint8_t notificationType) {
    if (discoveryId == 0 || notificationType > kDiscoverNtfMore) return {};
    // Jewel ID remains in NativeTarget::rawData; NCI Poll-A Type-1 parameters
    // have no NFCID1 or SEL_RES field.
    const std::array<std::uint8_t, 4> techParams{
        sensRes[0], sensRes[1], 0x00, 0x00
    };
    std::vector<std::uint8_t> payload{
        discoveryId, kProtocolType1Tag, kRfTechModePollA,
        static_cast<std::uint8_t>(techParams.size())
    };
    payload.insert(payload.end(), techParams.begin(), techParams.end());
    payload.push_back(notificationType);
    return Control(kMessageNotification, kRfGroup, kRfDiscover, payload);
}

inline std::vector<std::uint8_t> TypeBDiscoveryNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> sensbResponse,
    std::uint8_t notificationType,
    std::uint8_t protocol = kProtocolIsoDep) {
    if (discoveryId == 0 || sensbResponse.size() != 12 || sensbResponse[0] != 0x50 ||
        (protocol != kProtocolIsoDep && protocol != kProtocolUndetermined) ||
        notificationType > kDiscoverNtfMore) return {};
    // NCI Table 56 carries SENSB_RES bytes 2..12/13, excluding the 0x50
    // response code. A standard 12-byte ATQB therefore contributes 11 bytes.
    std::vector<std::uint8_t> payload{
        discoveryId, protocol, kRfTechModePollB, 0x0C, 0x0B
    };
    payload.insert(payload.end(), sensbResponse.begin() + 1, sensbResponse.end());
    payload.push_back(notificationType);
    return Control(kMessageNotification, kRfGroup, kRfDiscover, payload);
}

inline std::vector<std::uint8_t> TypeFDiscoveryNotificationForTarget(
    std::uint8_t discoveryId, std::uint8_t bitRate,
    std::span<const std::uint8_t> sensfResponse, std::uint8_t protocol,
    std::uint8_t notificationType) {
    if (discoveryId == 0 || (bitRate != 1 && bitRate != 2) ||
        (sensfResponse.size() != 16 && sensfResponse.size() != 18) ||
        (protocol != kProtocolType3Tag && protocol != kProtocolNfcDep) ||
        notificationType > kDiscoverNtfMore) return {};
    std::vector<std::uint8_t> payload{
        discoveryId, protocol, kRfTechModePollF,
        static_cast<std::uint8_t>(2 + sensfResponse.size()),
        bitRate, static_cast<std::uint8_t>(sensfResponse.size())
    };
    payload.insert(payload.end(), sensfResponse.begin(), sensfResponse.end());
    payload.push_back(notificationType);
    return Control(kMessageNotification, kRfGroup, kRfDiscover, payload);
}

inline std::vector<std::uint8_t> Pn532DiscoveryNotificationForTarget(
    const NativeTarget& target, std::uint8_t discoveryId,
    std::uint8_t notificationType) {
    const std::span<const std::uint8_t> raw(target.rawData.data(), target.rawData.size());
    if (discoveryId == 0 || raw.empty()) return {};

    if (target.pollType == 0x40) {
        if (!IsNfcDepTarget(target)) return {};
        const std::array<std::uint8_t, 2> atqa{raw[1], raw[2]};
        return TypeADiscoveryNotificationForProtocol(
            discoveryId, kProtocolNfcDep, target.uid, atqa, target.sak,
            notificationType);
    }
    if (target.pollType == 0x41 || target.pollType == 0x42) {
        if (!IsNfcDepTarget(target)) return {};
        const std::uint8_t bitRate = target.pollType == 0x42 ? 2 : 1;
        return TypeFDiscoveryNotificationForTarget(
            discoveryId, bitRate, raw.subspan(3, raw[1] - 2),
            kProtocolNfcDep, notificationType);
    }

    if (target.pollType == 0x10 || target.pollType == 0x20) {
        if (raw.size() < 5 || raw[0] != target.targetNumber) return {};
        const std::size_t uidLength = raw[4];
        if (uidLength == 0 || uidLength > raw.size() - 5) return {};
        const auto uid = raw.subspan(5, uidLength);
        const std::array<std::uint8_t, 2> atqa{raw[1], raw[2]};
        const std::uint8_t sak = raw[3];
        if (target.pollType == 0x10 && (sak & 0x60) != 0) {
            // Do not classify incomplete ISO-DEP/NFC-DEP AutoPoll records as
            // MIFARE. Those protocols require their own resolved poll types.
            return {};
        }
        const std::uint8_t protocol = target.pollType == 0x20 ? kProtocolIsoDep :
            sak == 0x00 ? kProtocolType2Tag : kProtocolMifare;
        return TypeADiscoveryNotificationForProtocol(
            discoveryId, protocol, uid, atqa, sak, notificationType);
    }

    if (target.pollType == 0x03) {
        if (raw.size() < 14 || raw[0] != target.targetNumber ||
            raw.size() != 14u + raw[13]) return {};
        const std::uint8_t protocol = raw[13] > 0
            ? kProtocolIsoDep : kProtocolUndetermined;
        return TypeBDiscoveryNotificationForTarget(
            discoveryId, raw.subspan(1, 12), notificationType, protocol);
    }

    if (target.pollType == 0x23) {
        // AutoPoll Type-B record: Tg, 12-byte ATQB, ATTRIB_RES length, ATTRIB_RES.
        if (raw.size() < 14 || raw[0] != target.targetNumber ||
            static_cast<std::size_t>(14 + raw[13]) != raw.size()) return {};
        return TypeBDiscoveryNotificationForTarget(
            discoveryId, raw.subspan(1, 12), notificationType);
    }

    if (target.pollType == 0x11 || target.pollType == 0x12) {
        // Type-3 POL_RES contains the real SENSF_RES following Tg, length,
        // and response code. No DEP extension is accepted on this path.
        if (raw.size() < 19 || raw[0] != target.targetNumber ||
            (raw[1] != 18 && raw[1] != 20) || raw[2] != 0x01) return {};
        const std::size_t pollResponseLength = raw[1];
        const std::size_t baseLength = 1 + pollResponseLength;
        if (raw.size() != baseLength) return {};
        const std::uint8_t bitRate = target.pollType == 0x12 ? 2 : 1;
        const std::uint8_t protocol = kProtocolType3Tag;
        return TypeFDiscoveryNotificationForTarget(
            discoveryId, bitRate, raw.subspan(3, pollResponseLength - 2),
            protocol, notificationType);
    }

    if (target.pollType == 0x04) {
        if (!IsType1FrameTarget(target)) return {};
        const std::array<std::uint8_t, 2> sensRes{raw[1], raw[2]};
        return Type1DiscoveryNotificationForTarget(discoveryId, sensRes, notificationType);
    }
    // NFC-DEP targets are retained by the inventory parser, but this branch
    // does not advertise them until the NFC-DEP RF interface/data path exists.
    return {};
}

inline std::vector<std::uint8_t> TypeBFrameActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> sensbResponse) {
    if (discoveryId == 0 || sensbResponse.size() != 12 || sensbResponse[0] != 0x50) return {};
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceFrame, kProtocolUndetermined,
        kRfTechModePollB, 0x3E, 0x01, 0x0C, 0x0B
    };
    payload.insert(payload.end(), sensbResponse.begin() + 1, sensbResponse.end());
    payload.push_back(kRfTechModePollB);
    payload.push_back(0x00); // TX 106 kbit/s.
    payload.push_back(0x00); // RX 106 kbit/s.
    payload.push_back(0x00); // No Frame-interface activation parameters.
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> NfcDepActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::uint8_t techMode, std::uint8_t bitRate,
    std::span<const std::uint8_t> technologyParameters,
    std::span<const std::uint8_t> atrResponse) {
    if (discoveryId == 0 ||
        (techMode != kRfTechModePollA && techMode != kRfTechModePollF) ||
        (techMode == kRfTechModePollA && bitRate != 0) ||
        (techMode == kRfTechModePollF && bitRate != 1 && bitRate != 2) ||
        technologyParameters.empty() || technologyParameters.size() > 32 ||
        atrResponse.size() < 15 || atrResponse.size() > 220)
        return {};
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceNfcDep, kProtocolNfcDep, techMode,
        kMaxDataPacketPayload, 0x01,
        static_cast<std::uint8_t>(technologyParameters.size())
    };
    payload.insert(payload.end(), technologyParameters.begin(), technologyParameters.end());
    payload.push_back(techMode);
    payload.push_back(bitRate);
    payload.push_back(bitRate);
    payload.push_back(static_cast<std::uint8_t>(atrResponse.size() + 1));
    payload.push_back(static_cast<std::uint8_t>(atrResponse.size()));
    payload.insert(payload.end(), atrResponse.begin(), atrResponse.end());
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> Type3FrameActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::uint8_t bitRate,
    std::span<const std::uint8_t> sensfResponse) {
    if (discoveryId == 0 || (bitRate != 1 && bitRate != 2) ||
        (sensfResponse.size() != 16 && sensfResponse.size() != 18))
        return {};
    // Type-3 Frame activation carries the real SENSF_RES technology parameters;
    // the data-exchange rate is the same 212/424 kbps rate used for polling.
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceFrame, kProtocolType3Tag,
        kRfTechModePollF, 0x3E, 0x01,
        static_cast<std::uint8_t>(2 + sensfResponse.size()),
        bitRate, static_cast<std::uint8_t>(sensfResponse.size())
    };
    payload.insert(payload.end(), sensfResponse.begin(), sensfResponse.end());
    payload.push_back(kRfTechModePollF);
    payload.push_back(bitRate);
    payload.push_back(bitRate);
    payload.push_back(0x00);
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> Type1FrameActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t, 2> sensRes) {
    if (discoveryId == 0) return {};
    // Type-1/Jewel has SENS_RES but no NFCID1 or SEL_RES in NCI's
    // NFC-A technology-specific activation parameters.
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceFrame, kProtocolType1Tag,
        kRfTechModePollA, 0x3E, 0x01,
        0x04, sensRes[0], sensRes[1], 0x00, 0x00,
        kRfTechModePollA, 0x00, 0x00, 0x00
    };
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> TypeAFrameActivatedNotificationForProtocol(
    std::uint8_t discoveryId, std::uint8_t protocol,
    std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak) {
    if (discoveryId == 0 || !IsValidNfcId1Length(nfcid1.size()) ||
        (protocol != kProtocolType2Tag && protocol != kProtocolMifare) ||
        (protocol == kProtocolType2Tag && sak != 0x00) ||
        (protocol == kProtocolMifare && (sak == 0x00 || (sak & 0x60) != 0)))
        return {};
    // NCI 1.0 Frame activation has no Activation Parameters. The DH performs
    // the Type-2 or MIFARE command exchange itself over subsequent DATA messages.
    const auto techParamsLength = static_cast<std::uint8_t>(5 + nfcid1.size());
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceFrame, protocol,
        kRfTechModePollA, 0x3E, 0x01,
        techParamsLength,
        atqa[0], atqa[1], static_cast<std::uint8_t>(nfcid1.size())
    };
    payload.insert(payload.end(), nfcid1.begin(), nfcid1.end());
    payload.push_back(0x01);
    payload.push_back(sak);
    payload.push_back(kRfTechModePollA);
    payload.push_back(0x00);
    payload.push_back(0x00);
    payload.push_back(0x00);
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> TypeAFrameActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak) {
    return TypeAFrameActivatedNotificationForProtocol(
        discoveryId, kProtocolType2Tag, nfcid1, atqa, sak);
}

inline std::vector<std::uint8_t> TypeAActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> nfcid1,
    std::span<const std::uint8_t, 2> atqa, std::uint8_t sak,
    std::span<const std::uint8_t> atsResponseParameters) {
    // atsResponseParameters contains the ATS bytes beginning at T0 (TL omitted),
    // exactly as required by NCI RF_INTF_ACTIVATED_NTF. An empty span means
    // ATS was not supplied by the physical reader; do not synthesize one.
    if (discoveryId == 0 || !IsValidNfcId1Length(nfcid1.size()) ||
        (sak & 0x20) == 0 || !IsValidAtsResponseParameters(atsResponseParameters)) return {};
    const auto atsLength = static_cast<std::uint8_t>(atsResponseParameters.size());
    const auto activationParametersLength = static_cast<std::uint8_t>(1 + atsLength);
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceIsoDep, kProtocolIsoDep,
        kRfTechModePollA, kMaxDataPacketPayload, 0x01,
        static_cast<std::uint8_t>(5 + nfcid1.size()),
        atqa[0], atqa[1], static_cast<std::uint8_t>(nfcid1.size())
    };
    payload.insert(payload.end(), nfcid1.begin(), nfcid1.end());
    payload.push_back(0x01);
    payload.push_back(sak);
    payload.push_back(0x00); // NFC-A poll
    payload.push_back(0x00); // TX 106 kbit/s
    payload.push_back(0x00); // RX 106 kbit/s
    payload.push_back(activationParametersLength);
    payload.push_back(atsLength);
    payload.insert(payload.end(), atsResponseParameters.begin(), atsResponseParameters.end());
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

inline std::vector<std::uint8_t> TypeBActivatedNotificationForTarget(
    std::uint8_t discoveryId, std::span<const std::uint8_t> sensbResponse,
    std::span<const std::uint8_t> attribResponse) {
    // RF_INTF_ACTIVATED_NTF carries SENSB_RES in RF technology parameters
    // and the real ATTRIB_RES in activation parameters. Empty ATTRIB_RES is
    // represented as length zero; no bytes are synthesized.
    if (discoveryId == 0 || sensbResponse.size() != 12 || sensbResponse[0] != 0x50 ||
        attribResponse.size() > 240) return {};
    const auto activationParamsLength = static_cast<std::uint8_t>(1 + attribResponse.size());
    std::vector<std::uint8_t> payload{
        discoveryId, kRfInterfaceIsoDep, kProtocolIsoDep,
        kRfTechModePollB, kMaxDataPacketPayload, 0x01, 0x0C, 0x0B
    };
    payload.insert(payload.end(), sensbResponse.begin() + 1, sensbResponse.end());
    payload.push_back(0x00); // data exchange mode
    payload.push_back(0x00); // TX 106 kbit/s
    payload.push_back(0x00); // RX 106 kbit/s
    payload.push_back(activationParamsLength);
    payload.push_back(static_cast<std::uint8_t>(attribResponse.size()));
    payload.insert(payload.end(), attribResponse.begin(), attribResponse.end());
    return Control(kMessageNotification, kRfGroup, kRfIntfActivated, payload);
}

// Resolve the one physical target's protocol and default poll-side RF interface.
// NCI 1.0 requires the NFCC to activate a single endpoint/protocol itself; the
// DH only selects after a multi-endpoint or multi-protocol discovery batch.
inline bool ResolveTargetProtocolInterface(
    const NativeTarget& target, std::span<const RfProtocolMapping> mappings,
    std::uint8_t& protocol, std::uint8_t& rfInterface) noexcept {
    protocol = 0;
    rfInterface = 0;
    if (IsIsoDepTarget(target)) {
        protocol = kProtocolIsoDep;
    } else if (IsType1FrameTarget(target)) {
        protocol = kProtocolType1Tag;
    } else if (IsType2FrameTarget(target)) {
        protocol = kProtocolType2Tag;
    } else if (IsMifareFrameTarget(target)) {
        protocol = kProtocolMifare;
    } else if (IsType3FrameTarget(target)) {
        protocol = kProtocolType3Tag;
    } else if (IsTypeBFrameTarget(target)) {
        protocol = kProtocolUndetermined;
    } else {
        return false; // NFC-DEP and unknown records are not advertised as active.
    }
    rfInterface = GetRfInterfaceForProtocol(mappings, protocol, true);
    // This HAL implements ISO-DEP APDUs on ISO-DEP and technology frames on
    // Frame. Do not claim support for an interface whose data path is absent.
    if ((protocol == kProtocolIsoDep && rfInterface != kRfInterfaceIsoDep) ||
        (protocol != kProtocolIsoDep && rfInterface != kRfInterfaceFrame))
        return false;
    return true;
}

inline std::vector<std::uint8_t> TargetActivatedNotification(
    const NativeTarget& target, std::uint8_t discoveryId,
    std::uint8_t protocol, std::uint8_t rfInterface) {
    if (discoveryId == 0 || target.targetNumber == 0) return {};
    if (rfInterface == kRfInterfaceIsoDep && protocol == kProtocolIsoDep) {
        if (target.pollType == 0x10 || target.pollType == 0x20) {
            // Discovery classification does not require ATS, but NCI ISO-DEP
            // activation parameters for Type-A must carry the genuine RATS
            // response. Never fabricate an empty ATS to force activation.
            if ((target.sak & 0x20) == 0 || target.ats.empty()) return {};
            return TypeAActivatedNotificationForTarget(
                discoveryId, target.uid, target.atqa, target.sak, target.ats);
        }
        if (target.pollType == 0x23 || target.pollType == 0x03) {
            const auto raw = std::span<const std::uint8_t>(target.rawData);
            if (raw.size() >= 14 && raw[0] == target.targetNumber &&
                static_cast<std::size_t>(14 + raw[13]) == raw.size() && raw[13] != 0)
                return TypeBActivatedNotificationForTarget(
                    discoveryId, raw.subspan(1, 12), raw.subspan(14, raw[13]));
        }
        return {};
    }
    if (rfInterface != kRfInterfaceFrame) return {};
    if (protocol == kProtocolType1Tag && IsType1FrameTarget(target))
        return Type1FrameActivatedNotificationForTarget(discoveryId, target.atqa);
    if ((protocol == kProtocolType2Tag || protocol == kProtocolMifare) &&
        (IsType2FrameTarget(target) || IsMifareFrameTarget(target)))
        return TypeAFrameActivatedNotificationForProtocol(
            discoveryId, protocol, target.uid, target.atqa, target.sak);
    if (protocol == kProtocolType3Tag && IsType3FrameTarget(target)) {
        const auto raw = std::span<const std::uint8_t>(target.rawData);
        const std::uint8_t bitRate = target.pollType == 0x12 ? 2 : 1;
        return Type3FrameActivatedNotificationForTarget(
            discoveryId, bitRate, raw.subspan(3, raw[1] - 2));
    }
    if (protocol == kProtocolUndetermined && IsTypeBFrameTarget(target)) {
        const auto raw = std::span<const std::uint8_t>(target.rawData);
        return TypeBFrameActivatedNotificationForTarget(discoveryId, raw.subspan(1));
    }
    return {};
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
    std::span<const std::uint8_t> payload, std::uint8_t connectionId = 0,
    std::size_t maxPayload = kMaxDataPacketPayload) {
    if (connectionId > 0x0F || maxPayload == 0 || maxPayload > 0xFF) return {};
    std::vector<std::vector<std::uint8_t>> packets;
    if (payload.empty()) {
        packets.push_back(DataPacket(payload, connectionId, false));
        return packets;
    }
    for (std::size_t offset = 0; offset < payload.size();) {
        const std::size_t count = std::min<std::size_t>(
            maxPayload, payload.size() - offset);
        const bool more = offset + count < payload.size();
        packets.push_back(DataPacket(payload.subspan(offset, count), connectionId, more));
        offset += count;
    }
    return packets;
}

}  // namespace WN::Nfc::Nci
