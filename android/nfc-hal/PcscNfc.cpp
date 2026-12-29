// WSA-Next © 2026 Marek Wesołowski
// NCI 1.0 software NFCC for the native PN532 NFC-A/ISO-DEP reader bridge.
// Only real UID/ATQA/SAK/ATS metadata is advertised; APDUs are forwarded to the
// Windows reader bridge only after Android selects and activates the physical target.
#define LOG_TAG "android.hardware.nfc@1.2-service.pcsc"

#include "PcscNfc.h"

#include <android/hardware/nfc/1.0/types.h>
#include <android/hardware/nfc/1.1/types.h>

#include "Nci.h"
#include "Wire.h"

#include <android/log.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/un.h>
#include <unistd.h>

#include <algorithm>
#include <cstddef>
#include <array>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace android::hardware::nfc::V1_2::implementation {
using android::hardware::hidl_vec;
using android::hardware::nfc::V1_0::NfcStatus;
using android::hardware::nfc::V1_0::INfcClientCallback;
using INfcClientCallback11 = android::hardware::nfc::V1_1::INfcClientCallback;
using android::hardware::nfc::V1_1::NfcEvent;
namespace {

using WN::Nfc::Nci::PacketView;
using WN::Nfc::Wire::Frame;
using WN::Nfc::Wire::Type;

constexpr char kBridgeSocketName[] = "nfc-pcsc";
// Logged at every HIDL open so device logs can prove which HAL artifact is installed.
constexpr char kHalBuildId[] = "pn532-aosp12-nfca-isodep-nxp-flow-1";
constexpr std::uint8_t kCoreSetConfig = 0x02;
constexpr std::uint8_t kCoreGetConfig = 0x03;
constexpr std::uint8_t kCoreConnCreate = 0x04;
constexpr std::uint8_t kCoreConnClose = 0x05;
constexpr std::uint8_t kRfSetListenModeRouting = 0x01;
constexpr std::uint8_t kRfGetListenModeRouting = 0x02;
constexpr std::uint8_t kRfT3tPolling = 0x08;
constexpr std::uint8_t kRfParameterUpdate = 0x0B;
constexpr std::uint8_t kNfceeGroup = 0x02;
constexpr std::uint8_t kNfceeDiscover = 0x00;
constexpr std::uint8_t kNfceeModeSet = 0x01;
constexpr std::uint8_t kProprietaryGroup = 0x0F;
constexpr std::uint8_t kAndroidOid = 0x0C;
constexpr std::uint8_t kAndroidGetCaps = 0x00;

bool DecodeReaderState(const Frame& frame, bool& ready,
                       std::vector<std::uint8_t>& atr,
                       std::vector<WN::Nfc::Nci::NativeTarget>& targets) {
    using WN::Nfc::Nci::IsValidNfcId1Length;
    if (frame.type != Type::ReaderState || frame.payload.size() < 4) return false;
    const std::uint8_t state = frame.payload[0];
    if (state > 2) return false;
    const std::size_t atrLength =
        (static_cast<std::size_t>(frame.payload[2]) << 8) | frame.payload[3];
    const std::size_t base = 4 + atrLength;
    if (base > frame.payload.size()) return false;
    const bool hasError = state == 2 && frame.payload.size() == base + 4;
    targets.clear();
    if (state == 2 && hasError) { ready = false; atr.clear(); return true; }
    atr.clear();
    if (atrLength) atr.assign(frame.payload.begin() + 4,
                              frame.payload.begin() + static_cast<std::ptrdiff_t>(base));
    if (frame.payload.size() == base) {
        ready = state == 1;
        return state != 2;
    }
    if (frame.payload.size() < base + 2) return false;
    const std::uint8_t version = frame.payload[base];
    std::size_t off = base + 1;
    if (version == 1) {
        const std::size_t uidLength = frame.payload[off++];
        if (!IsValidNfcId1Length(uidLength) || off + uidLength + 4 > frame.payload.size()) return false;
        WN::Nfc::Nci::NativeTarget target{};
        target.targetNumber = 1;
        target.uid.assign(frame.payload.begin() + static_cast<std::ptrdiff_t>(off),
                          frame.payload.begin() + static_cast<std::ptrdiff_t>(off + uidLength));
        off += uidLength;
        target.atqa[0] = frame.payload[off++];
        target.atqa[1] = frame.payload[off++];
        target.sak = frame.payload[off++];
        const std::size_t atsLength = frame.payload[off++];
        if (atsLength > 20 || off + atsLength != frame.payload.size()) return false;
        target.ats.assign(frame.payload.begin() + static_cast<std::ptrdiff_t>(off), frame.payload.end());
        targets.push_back(std::move(target));
    } else if (version == 2) {
        const std::size_t count = frame.payload[off++];
        if (count > 2) return false;
        for (std::size_t i = 0; i < count; ++i) {
            if (off + 2 > frame.payload.size()) return false;
            WN::Nfc::Nci::NativeTarget target{};
            target.targetNumber = frame.payload[off++];
            const std::size_t uidLength = frame.payload[off++];
            if ((target.targetNumber != 1 && target.targetNumber != 2) ||
                !IsValidNfcId1Length(uidLength) || off + uidLength + 4 > frame.payload.size()) return false;
            for (const auto& existing : targets)
                if (existing.targetNumber == target.targetNumber) return false;
            target.uid.assign(frame.payload.begin() + static_cast<std::ptrdiff_t>(off),
                              frame.payload.begin() + static_cast<std::ptrdiff_t>(off + uidLength));
            off += uidLength;
            target.atqa[0] = frame.payload[off++];
            target.atqa[1] = frame.payload[off++];
            target.sak = frame.payload[off++];
            const std::size_t atsLength = frame.payload[off++];
            if (atsLength > 20 || off + atsLength > frame.payload.size()) return false;
            target.ats.assign(frame.payload.begin() + static_cast<std::ptrdiff_t>(off),
                              frame.payload.begin() + static_cast<std::ptrdiff_t>(off + atsLength));
            off += atsLength;
            targets.push_back(std::move(target));
        }
        if (off != frame.payload.size()) return false;
    } else if (version == 3) {
        const std::size_t count = frame.payload[off++];
        if (count > 2) return false;
        for (std::size_t i = 0; i < count; ++i) {
            if (off + 3 > frame.payload.size()) return false;
            WN::Nfc::Nci::NativeTarget target{};
            target.targetNumber = frame.payload[off++];
            target.pollType = frame.payload[off++];
            const std::size_t rawLength = frame.payload[off++];
            if ((target.targetNumber != 1 && target.targetNumber != 2) ||
                rawLength == 0 || rawLength > 64 || off + rawLength > frame.payload.size()) return false;
            target.rawData.assign(frame.payload.begin() + static_cast<std::ptrdiff_t>(off),
                                  frame.payload.begin() + static_cast<std::ptrdiff_t>(off + rawLength));
            off += rawLength;
            const auto& raw = target.rawData;
            const std::uint8_t rawTg = raw[0];
            if (rawTg != target.targetNumber) return false;
            if (target.pollType == 0x10 || target.pollType == 0x20 || target.pollType == 0x40) {
                if (raw.size() < 5 || raw[4] == 0 || 5u + raw[4] > raw.size()) return false;
                target.atqa = {raw[1], raw[2]};
                target.sak = raw[3];
                const std::size_t uidLength = raw[4];
                target.uid.assign(raw.begin() + 5, raw.begin() + static_cast<std::ptrdiff_t>(5 + uidLength));
                const std::size_t atsOffset = 5 + uidLength;
                if ((target.sak & 0x20) != 0 && atsOffset < raw.size()) {
                    const std::size_t tl = raw[atsOffset];
                    if (tl >= 2 && atsOffset + tl == raw.size())
                        target.ats.assign(raw.begin() + static_cast<std::ptrdiff_t>(atsOffset + 1), raw.end());
                }
            } else if (target.pollType == 0x04) {
                // Jewel AutoPoll: Tg, two-byte SENS_RES, and four-byte JEWELID.
                if (raw.size() != 7) return false;
                target.atqa = {raw[1], raw[2]};
            }
            for (const auto& existing : targets)
                if (existing.targetNumber == target.targetNumber) return false;
            targets.push_back(std::move(target));
        }
        if (off != frame.payload.size()) return false;
    } else {
        return false;
    }
    ready = state == 1;
    if (state == 2) return false;
    return true;
}
bool SendAll(int fd, std::span<const std::uint8_t> bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const ssize_t count = TEMP_FAILURE_RETRY(::send(fd, bytes.data() + sent, bytes.size() - sent, MSG_NOSIGNAL));
        if (count <= 0) return false;
        sent += static_cast<std::size_t>(count);
    }
    return true;
}

bool ReceiveAll(int fd, std::span<std::uint8_t> bytes, int timeoutMs) {
    std::size_t received = 0;
    const auto deadline = std::chrono::steady_clock::now() +
                          std::chrono::milliseconds(timeoutMs);
    while (received < bytes.size()) {
        const auto remaining = std::chrono::duration_cast<std::chrono::milliseconds>(
            deadline - std::chrono::steady_clock::now()).count();
        if (remaining <= 0) return false;

        pollfd descriptor{};
        descriptor.fd = fd;
        descriptor.events = POLLIN;
        const int ready = TEMP_FAILURE_RETRY(
            ::poll(&descriptor, 1, static_cast<int>(remaining)));
        if (ready <= 0 || !(descriptor.revents & (POLLIN | POLLHUP))) return false;

        const ssize_t count = TEMP_FAILURE_RETRY(
            ::recv(fd, bytes.data() + received, bytes.size() - received, 0));
        if (count <= 0) return false;
        received += static_cast<std::size_t>(count);
    }
    return true;
}

std::uint32_t ReadU32(std::span<const std::uint8_t> bytes) {
    return (static_cast<std::uint32_t>(bytes[0]) << 24) |
           (static_cast<std::uint32_t>(bytes[1]) << 16) |
           (static_cast<std::uint32_t>(bytes[2]) << 8) |
           static_cast<std::uint32_t>(bytes[3]);
}

std::string FormatBytes(std::span<const std::uint8_t> bytes) {
    constexpr char kHex[] = "0123456789ABCDEF";
    std::string result;
    result.reserve(bytes.size() * 3);
    for (std::size_t i = 0; i < bytes.size(); ++i) {
        if (i != 0) result.push_back(' ');
        result.push_back(kHex[bytes[i] >> 4]);
        result.push_back(kHex[bytes[i] & 0x0F]);
    }
    return result;
}

bool SendEventAsync(const android::sp<INfcClientCallback>& callback,
                    const android::sp<INfcClientCallback11>& callback11,
                    NfcEvent event, NfcStatus status) {
    if (!callback) return false;
    try {
        // HIDL open() is called synchronously by JNI while DownloadFirmware()
        // holds its callback mutex. Dispatch OPEN_CPLT off-thread to avoid the
        // same lock inversion that the previous Binder implementation avoided.
        std::thread([callback, callback11, event, status] {
            const auto eventId = static_cast<int>(event);
            const auto statusId = static_cast<int>(status);
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "sendEvent async BEGIN event=%d status=%d callback=%p callback11=%p",
                                eventId, statusId, callback.get(), callback11.get());
            const auto started = std::chrono::steady_clock::now();
            android::hardware::Return<void> result = callback11
                ? callback11->sendEvent_1_1(event, status)
                : callback->sendEvent(static_cast<android::hardware::nfc::V1_0::NfcEvent>(event), status);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            if (!result.isOk()) {
                __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                    "sendEvent async HIDL callback FAILED event=%d status=%d elapsed_ms=%lld: %s",
                                    eventId, statusId, static_cast<long long>(elapsed),
                                    result.description().c_str());
            } else {
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "sendEvent async HIDL callback RETURNED OK event=%d status=%d elapsed_ms=%lld",
                                    eventId, statusId, static_cast<long long>(elapsed));
            }
        }).detach();
        return true;
    } catch (const std::system_error& error) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "sendEvent async thread creation failed event=%d status=%d: %s",
                            static_cast<int>(event), static_cast<int>(status), error.what());
        return false;
    }
}

// Log NCI headers and lengths only. APDU payloads can contain sensitive card data,
// so the diagnostic path deliberately never prints packet contents.
void LogNciPacket(const char* direction, std::span<const std::uint8_t> packet) {
    if (packet.size() < 3) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "%s malformed NCI packet (%zu bytes)",
                            direction, packet.size());
        return;
    }

    const std::uint8_t messageType = packet[0] & 0xE0;
    const std::uint8_t groupOrConnection = packet[0] & 0x0F;
    const std::uint8_t opcode = packet[1] & 0x3F;
    if (messageType == WN::Nfc::Nci::kMessageData) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "%s NCI DATA conn=%u pbf=%u rfu=%u payload=%u",
                            direction, static_cast<unsigned>(groupOrConnection),
                            static_cast<unsigned>((packet[0] & 0x10) != 0),
                            static_cast<unsigned>(packet[1]),
                            static_cast<unsigned>(packet[2]));
    } else {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "%s NCI CTRL mt=0x%02X gid=%u oid=0x%02X payload=%u bytes=[%s]",
                            direction, static_cast<unsigned>(messageType),
                            static_cast<unsigned>(groupOrConnection),
                            static_cast<unsigned>(opcode),
                            static_cast<unsigned>(packet[2]),
                            FormatBytes(packet).c_str());

        if (messageType == WN::Nfc::Nci::kMessageNotification &&
            groupOrConnection == WN::Nfc::Nci::kRfGroup &&
            opcode == WN::Nfc::Nci::kRfIntfActivated && packet[2] >= 6) {
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "%s RF_INTF_ACTIVATED: discovery_id=%u interface=0x%02X protocol=0x%02X max_data=%u initial_credits=%u",
                                direction, static_cast<unsigned>(packet[3]),
                                static_cast<unsigned>(packet[4]),
                                static_cast<unsigned>(packet[5]),
                                static_cast<unsigned>(packet[7]),
                                static_cast<unsigned>(packet[8]));
        } else if (messageType == WN::Nfc::Nci::kMessageNotification &&
                   groupOrConnection == WN::Nfc::Nci::kCoreGroup &&
                   opcode == WN::Nfc::Nci::kCoreConnCredits && packet[2] >= 1) {
            const std::size_t entries = packet[3];
            if (packet[2] == 1 + entries * 2) {
                for (std::size_t i = 0; i < entries; ++i) {
                    const std::size_t offset = 4 + i * 2;
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                        "%s CORE_CONN_CREDITS: conn=%u credits=%u",
                                        direction,
                                        static_cast<unsigned>(packet[offset] & 0x0F),
                                        static_cast<unsigned>(packet[offset + 1]));
                }
            } else {
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "%s malformed CORE_CONN_CREDITS_NTF: length=%u entries=%zu",
                                    direction, static_cast<unsigned>(packet[2]), entries);
            }
        }
    }
}

}  // namespace

PcscNfc::~PcscNfc() {
    (void)close();
}

bool PcscNfc::IsOpened() {
    std::lock_guard<std::mutex> lock(mStateMutex);
    return mOpened;
}

bool PcscNfc::SendFrameLocked(Type type, std::span<const std::uint8_t> payload) {
    if (mBridgeFd < 0) return false;
    const auto bytes = WN::Nfc::Wire::Encode(type, payload);
    return !bytes.empty() && SendAll(mBridgeFd, bytes);
}

bool PcscNfc::ReceiveFrameLocked(Frame& frame, int timeoutMs) {
    if (mBridgeFd < 0) return false;
    std::array<std::uint8_t, WN::Nfc::Wire::kHeaderSize> header{};
    if (!ReceiveAll(mBridgeFd, header, timeoutMs)) return false;
    if (!std::equal(WN::Nfc::Wire::kMagic.begin(), WN::Nfc::Wire::kMagic.end(), header.begin()) ||
        header[4] != WN::Nfc::Wire::kVersion || header[5] < 1 ||
        header[5] > static_cast<std::uint8_t>(Type::DepReleaseResponse)) return false;

    const std::size_t length = (static_cast<std::size_t>(header[6]) << 24) |
                               (static_cast<std::size_t>(header[7]) << 16) |
                               (static_cast<std::size_t>(header[8]) << 8) |
                               static_cast<std::size_t>(header[9]);
    if (length > WN::Nfc::Wire::kMaxPayload) return false;

    frame.type = static_cast<Type>(header[5]);
    frame.payload.resize(length);
    return frame.payload.empty() || ReceiveAll(mBridgeFd, frame.payload, timeoutMs);
}

bool PcscNfc::StartBridge() {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[1] StartBridge entered; existing_fd=%d", mBridgeFd);
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    if (mBridgeFd >= 0) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "BRIDGE[1] reusing existing bridge fd=%d", mBridgeFd);
        return true;
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[2] creating AF_UNIX SOCK_STREAM socket");
    const int fd = ::socket(AF_UNIX, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        const int error = errno;
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[2] socket() failed errno=%d (%s)", error, strerror(error));
        return false;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[2] socket created fd=%d", fd);

    sockaddr_un address{};
    address.sun_family = AF_UNIX;
    address.sun_path[0] = '\0';
    std::memcpy(address.sun_path + 1, kBridgeSocketName, sizeof(kBridgeSocketName) - 1);
    constexpr socklen_t addressLength = static_cast<socklen_t>(
        offsetof(sockaddr_un, sun_path) + 1 + sizeof(kBridgeSocketName) - 1);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[3] connecting abstract @%s (address_length=%u)",
                        kBridgeSocketName, static_cast<unsigned>(addressLength));
    if (::connect(fd, reinterpret_cast<sockaddr*>(&address), addressLength) != 0) {
        const int error = errno;
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[3] connect @%s failed errno=%d (%s)",
                            kBridgeSocketName, error, strerror(error));
        ::close(fd);
        return false;
    }
    mBridgeFd = fd;
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[3] connected to abstract socket; fd=%d", fd);

    const std::array<std::uint8_t, 0> empty{};
    Frame frame;
    constexpr std::array<std::uint8_t, 4> expectedHelloPcsc{'P','C','S','C'};
    constexpr std::array<std::uint8_t, 4> expectedHelloPn532{'P','N','3','2'};
    bool cardReady = false;
    std::vector<std::uint8_t> cardAtr;
    std::vector<WN::Nfc::Nci::NativeTarget> cardTargets;

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "BRIDGE[4] sending HELLO");
    if (!SendFrameLocked(Type::Hello, empty)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[4] failed to send HELLO frame");
        DropBridgeLocked();
        return false;
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "BRIDGE[5] waiting for host HELLO");
    if (!ReceiveFrameLocked(frame, 2000)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[5] timed out/failed receiving host HELLO frame");
        DropBridgeLocked();
        return false;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[5] received frame type=%u payload=%zu",
                        static_cast<unsigned>(frame.type), frame.payload.size());
    if (frame.type != Type::Hello || frame.payload.size() != expectedHelloPcsc.size() ||
        (!std::equal(frame.payload.begin(), frame.payload.end(), expectedHelloPcsc.begin()) &&
         !std::equal(frame.payload.begin(), frame.payload.end(), expectedHelloPn532.begin()))) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[5] invalid host HELLO: type=%u payload=%zu",
                            static_cast<unsigned>(frame.type), frame.payload.size());
        DropBridgeLocked();
        return false;
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "BRIDGE[6] waiting for initial reader state");
    if (!ReceiveFrameLocked(frame, 2000)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[6] timed out/failed receiving initial reader state");
        DropBridgeLocked();
        return false;
    }
    if (!DecodeReaderState(frame, cardReady, cardAtr, cardTargets)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "BRIDGE[6] invalid reader-state frame: type=%u payload=%zu",
                            static_cast<unsigned>(frame.type), frame.payload.size());
        DropBridgeLocked();
        return false;
    }

    mCardReady = cardReady;
    const std::size_t atrSize = cardAtr.size();
    const std::size_t inventoryCount = cardTargets.size();
    const bool hasIsoDep = std::any_of(cardTargets.begin(), cardTargets.end(),
        [](const auto& target) { return WN::Nfc::Nci::IsIsoDepTarget(target); });
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        mCardAtr = std::move(cardAtr);
        mTargets = std::move(cardTargets);

    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "BRIDGE[7] handshake complete; card=%s ATR=%zu PN532_targets=%zu ISO-DEP=%u",
                        mCardReady ? "present" : "absent", atrSize, inventoryCount,
                        hasIsoDep ? 1u : 0u);
    return true;
}
void PcscNfc::DropBridgeLocked() {
    if (mBridgeFd >= 0) {
        (void)::shutdown(mBridgeFd, SHUT_RDWR);
        ::close(mBridgeFd);
        mBridgeFd = -1;
    }
    mCardReady = false;
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        mCardAtr.clear(); mTargets.clear(); mAdvertisedTargets.clear(); mActivePn532TargetNumber = 0;
    }
}

void PcscNfc::StopBridge() {
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    if (mBridgeFd >= 0) { const std::array<std::uint8_t,0> empty{}; (void)SendFrameLocked(Type::Close,empty); DropBridgeLocked(); }
}

bool PcscNfc::PollReaderStateLocked(bool& ready, bool pollInventory) {
    // The HAL-to-host request carries the real NCI discovery schedule. The
    // host/firmware applies each PN532 poll type at its requested frequency.
    std::vector<std::uint8_t> pollRequest;
    std::vector<std::pair<std::uint8_t, std::uint8_t>> profile;
    std::uint16_t totalDurationMs = 1000;
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        profile = mPn532PollProfile;
        if (pollInventory) {
            totalDurationMs = mEffectiveTotalDurationMs;
        } else {
            const auto configured = mConfigParameters.find(0x00);
            if (configured != mConfigParameters.end() && configured->second.size() == 2) {
                totalDurationMs = static_cast<std::uint16_t>(configured->second[0]) |
                    static_cast<std::uint16_t>(configured->second[1] << 8);
            }
        }
    }
    pollRequest.reserve(4 + profile.size() * 2);
    pollRequest.push_back(static_cast<std::uint8_t>(pollInventory ? 1 : 0));
    pollRequest.push_back(static_cast<std::uint8_t>(profile.size()));
    pollRequest.push_back(static_cast<std::uint8_t>(totalDurationMs));
    pollRequest.push_back(static_cast<std::uint8_t>(totalDurationMs >> 8));
    for (const auto& entry : profile) {
        pollRequest.push_back(entry.first);
        pollRequest.push_back(entry.second);
    }
    Frame frame;
    std::vector<std::uint8_t> atr;
    std::vector<WN::Nfc::Nci::NativeTarget> targets;
    if (!SendFrameLocked(Type::ReaderState, pollRequest) ||
        !ReceiveFrameLocked(frame, 2000) || !DecodeReaderState(frame, ready, atr, targets)) {
        ready = false; DropBridgeLocked(); return false;
    }
    if (ready) {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        mCardAtr = std::move(atr);
        mTargets = std::move(targets);

    }
    // Retain the last valid RF metadata across transient negative polls. The
    // poll worker clears it only after the target-loss debounce expires.
    return true;
}

bool PcscNfc::PollReaderState(bool& ready, bool pollInventory) {
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    ready = false;
    if (!PollReaderStateLocked(ready, pollInventory)) {
        const bool wasReady = mCardReady.exchange(false);
        if (wasReady) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "Reader transport lost; invalidating the active target");
        }
        return false;
    }

    // Positive observations are committed immediately. Negative observations
    // are debounced by PollLoop so one missed PN532 inventory cycle cannot
    // withdraw a stable ISO-DEP target.
    if (ready && !mCardReady.exchange(true)) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "Native PN532 RF target present");
    }
    return true;
}

bool PcscNfc::ExchangeApdu(std::span<const std::uint8_t> apdu, std::vector<std::uint8_t>& response) {
    // An empty NCI DATA payload is the ISO-DEP I_BLOCK presence check
    // configured through HIDL. The PN532 InDataExchange command accepts a
    // zero-byte INF field; normal APDUs still require at least four bytes.
    if ((!apdu.empty() && apdu.size() < 4) ||
        apdu.size() > WN::Nfc::Nci::kMaxReassembledApdu) return false;
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    const std::uint8_t targetNumber = mActivePn532TargetNumber.load();
    if (targetNumber == 0) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "APDU refused: no active PN532 target number");
        return false;
    }
    std::vector<std::uint8_t> request;
    request.reserve(apdu.size() + 1);
    request.push_back(targetNumber);
    request.insert(request.end(), apdu.begin(), apdu.end());
    if (!SendFrameLocked(Type::ApduRequest, request)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Reader bridge APDU request could not be sent: Tg=%u command=%zu bytes",
                            targetNumber, apdu.size());
        DropBridgeLocked();
        return false;
    }

    Frame frame;
    if (!ReceiveFrameLocked(frame, 2000)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Reader bridge APDU response timed out or disconnected");
        DropBridgeLocked();
        return false;
    }
    if (frame.type != Type::ApduResponse || frame.payload.size() < 4) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Invalid reader bridge APDU response: frame_type=%u payload=%zu bytes",
                            static_cast<unsigned>(frame.type), frame.payload.size());
        DropBridgeLocked();
        return false;
    }
    const std::uint32_t bridgeStatus = ReadU32(frame.payload);
    if (bridgeStatus != 0) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "Reader bridge APDU exchange failed: status=0x%08X response=%zu bytes",
                            bridgeStatus, frame.payload.size() - 4);
        return false;
    }
    response.assign(frame.payload.begin() + 4, frame.payload.end());
    if (response.size() >= 2) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "Reader bridge APDU exchange completed: Tg=%u command=%zu bytes response=%zu bytes SW=%02X%02X",
                            targetNumber, apdu.size(), response.size(),
                            static_cast<unsigned>(response[response.size() - 2]),
                            static_cast<unsigned>(response.back()));
    } else {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "Reader bridge APDU exchange returned a short response: command=%zu bytes response=%zu bytes",
                            apdu.size(), response.size());
    }
    return apdu.empty() || !response.empty();
}

bool PcscNfc::ExchangeFrame(std::span<const std::uint8_t> rfFrame,
                                 std::vector<std::uint8_t>& response) {
    // Frame-interface payloads are raw NFC-A frames, not ISO-DEP APDUs.
    // The current PN532 serial envelope is limited to one 62-byte RF frame.
    if (rfFrame.empty() || rfFrame.size() > 62) return false;
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    const std::uint8_t targetNumber = mActivePn532TargetNumber.load();
    if (targetNumber == 0 || mActiveRfInterface.load() !=
            WN::Nfc::Nci::kRfInterfaceFrame) return false;
    std::vector<std::uint8_t> request;
    request.reserve(rfFrame.size() + 1);
    request.push_back(targetNumber);
    request.insert(request.end(), rfFrame.begin(), rfFrame.end());
    if (!SendFrameLocked(Type::FrameRequest, request)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Reader bridge Frame request could not be sent: Tg=%u frame=%zu bytes",
                            targetNumber, rfFrame.size());
        DropBridgeLocked();
        return false;
    }
    Frame frame;
    if (!ReceiveFrameLocked(frame, 4000)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Reader bridge Frame response timed out or disconnected");
        DropBridgeLocked();
        return false;
    }
    if (frame.type != Type::FrameResponse || frame.payload.size() < 4) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Invalid reader bridge Frame response: type=%u payload=%zu",
                            static_cast<unsigned>(frame.type), frame.payload.size());
        DropBridgeLocked();
        return false;
    }
    const std::uint32_t bridgeStatus = ReadU32(frame.payload);
    if (bridgeStatus != 0) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "PN532 raw Frame exchange failed: status=0x%08X",
                            bridgeStatus);
        return false;
    }
    response.assign(frame.payload.begin() + 4, frame.payload.end());
    __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                        "PN532 raw Frame exchange completed: Tg=%u tx=%zu rx=%zu",
                        targetNumber, rfFrame.size(), response.size());
    return true;
}

bool PcscNfc::ActivateNfcDep(const WN::Nfc::Nci::NativeTarget& target,
                               std::span<const std::uint8_t> generalBytes,
                               std::vector<std::uint8_t>& atrResponse) {
    atrResponse.clear();
    if (target.targetNumber == 0 || target.targetNumber > 2 ||
        (target.pollType != 0x40 && target.pollType != 0x41 && target.pollType != 0x42) ||
        generalBytes.size() > 48) return false;
    std::vector<std::uint8_t> uid;
    if (target.pollType == 0x40) {
        if (target.uid.size() != 4) return false;
        uid = target.uid;
    } else if (!target.uid.empty()) {
        return false;
    }

    std::lock_guard<std::mutex> lock(mBridgeMutex);
    std::vector<std::uint8_t> request{
        target.targetNumber, target.pollType, static_cast<std::uint8_t>(uid.size())
    };
    request.insert(request.end(), uid.begin(), uid.end());
    request.push_back(static_cast<std::uint8_t>(generalBytes.size()));
    request.insert(request.end(), generalBytes.begin(), generalBytes.end());
    if (!SendFrameLocked(Type::DepActivateRequest, request)) {
        DropBridgeLocked();
        return false;
    }
    Frame frame;
    if (!ReceiveFrameLocked(frame, 5000)) {
        DropBridgeLocked();
        return false;
    }
    if (frame.type != Type::DepActivateResponse || frame.payload.size() < 6) {
        DropBridgeLocked();
        return false;
    }
    const std::uint32_t status = ReadU32(frame.payload);
    const std::size_t atrLength =
        (static_cast<std::size_t>(frame.payload[4]) << 8) | frame.payload[5];
    if (status != 0) return false;
    if (atrLength < 15 || atrLength != frame.payload.size() - 6) {
        DropBridgeLocked();
        return false;
    }
    atrResponse.assign(frame.payload.begin() + 6, frame.payload.end());
    mActivePn532TargetNumber = 1; // InJumpForDEP always returns Tg=1.
    return true;
}

bool PcscNfc::ExchangeNfcDep(std::span<const std::uint8_t> data,
                             std::vector<std::uint8_t>& response) {
    response.clear();
    if (data.empty() || data.size() > 252) return false;
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    if (mActiveRfInterface.load() != WN::Nfc::Nci::kRfInterfaceNfcDep ||
        mActivePn532TargetNumber.load() != 1) return false;
    std::vector<std::uint8_t> request;
    request.reserve(data.size() + 1);
    request.push_back(1);
    request.insert(request.end(), data.begin(), data.end());
    if (!SendFrameLocked(Type::DepDataRequest, request)) {
        DropBridgeLocked();
        return false;
    }
    Frame frame;
    if (!ReceiveFrameLocked(frame, 5000)) {
        DropBridgeLocked();
        return false;
    }
    if (frame.type != Type::DepDataResponse || frame.payload.size() < 6) {
        DropBridgeLocked();
        return false;
    }
    const std::uint32_t status = ReadU32(frame.payload);
    const std::size_t responseLength =
        (static_cast<std::size_t>(frame.payload[4]) << 8) | frame.payload[5];
    if (status != 0) return false;
    if (responseLength != frame.payload.size() - 6) {
        DropBridgeLocked();
        return false;
    }
    response.assign(frame.payload.begin() + 6, frame.payload.end());
    return true;
}

bool PcscNfc::ControlTarget(std::uint8_t targetNumber, std::uint8_t operation) {
    if (targetNumber > 2 || (targetNumber == 0 && operation != 0) ||
        operation > 4) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "PN532 target-control rejected locally: Tg=%u operation=%u",
                            targetNumber, operation);
        return false;
    }
    const std::uint8_t activeTarget = mActivePn532TargetNumber.load();
    bool knownTarget = targetNumber == 0 || targetNumber == activeTarget;
    if (operation == 4 || operation == 0 || operation == 3) {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        const bool advertised = std::any_of(mAdvertisedTargets.begin(), mAdvertisedTargets.end(),
            [targetNumber](const auto& target) { return target.targetNumber == targetNumber; });
        knownTarget = knownTarget || advertised;
    }
    if (!knownTarget) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "PN532 target-control refused unknown target: Tg=%u operation=%u activeTg=%u",
                            targetNumber, operation, activeTarget);
        return false;
    }

    const auto started = std::chrono::steady_clock::now();
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "PN532 target-control TX: Tg=%u operation=%u activeTg=%u",
                        targetNumber, operation, activeTarget);
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    const std::vector<std::uint8_t> request{targetNumber, operation};
    if (!SendFrameLocked(Type::DepReleaseRequest, request)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "PN532 target-control send failed: Tg=%u operation=%u",
                            targetNumber, operation);
        DropBridgeLocked();
        return false;
    }
    Frame frame;
    if (!ReceiveFrameLocked(frame, 2500)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "PN532 target-control timeout: Tg=%u operation=%u",
                            targetNumber, operation);
        DropBridgeLocked();
        return false;
    }
    if (frame.type != Type::DepReleaseResponse || frame.payload.size() != 4) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "PN532 target-control malformed response: Tg=%u operation=%u type=%u length=%zu",
                            targetNumber, operation, static_cast<unsigned>(frame.type),
                            frame.payload.size());
        DropBridgeLocked();
        return false;
    }
    const std::uint32_t bridgeStatus = ReadU32(frame.payload);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();
    __android_log_print(bridgeStatus == 0 ? ANDROID_LOG_INFO : ANDROID_LOG_WARN,
                        LOG_TAG,
                        "PN532 target-control RX: Tg=%u operation=%u bridgeStatus=0x%08X elapsed_ms=%lld result=%s",
                        targetNumber, operation, bridgeStatus,
                        static_cast<long long>(elapsed),
                        bridgeStatus == 0 ? "success" : "failure");
    return bridgeStatus == 0;
}

void PcscNfc::SendNci(std::vector<std::uint8_t> packet) {
    if (packet.empty()) return;
    LogNciPacket("TX", packet);
    android::sp<INfcClientCallback> callback;
    android::sp<INfcClientCallback11> callback11;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        callback = mCallback;
        callback11 = mCallback11;
    }
    if (!callback) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "sendData has no registered HIDL NFC callback");
        return;
    }
    hidl_vec<std::uint8_t> payload(packet.size());
    std::copy(packet.begin(), packet.end(), payload.begin());
    const auto result = callback11 ? callback11->sendData(payload) : callback->sendData(payload);
    if (!result.isOk()) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "sendData HIDL callback failed: %s",
                            result.description().c_str());
    }
}

void PcscNfc::InvalidateApduSession() {
    // Bump first: an APDU already in ExchangeApdu() will be discarded when it
    // returns, even if Android has activated another target in the meantime.
    mActivationEpoch.fetch_add(1);
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        mPendingData.Reset();
    }
    {
        std::lock_guard<std::mutex> queueLock(mApduQueueMutex);
        mApduQueue.clear();
    }
}

void PcscNfc::SendDeactivation(std::uint8_t type, std::uint8_t reason) {
    mActivated = false;
    mActiveRfInterface = 0;
    mActiveProtocol = 0;
    mActiveRfTechMode = 0;
    mActiveTxBitRate = 0;
    mActiveRxBitRate = 0;
    mActivatedTargetId = 0;
            mActivePn532TargetNumber = 0;
    InvalidateApduSession();
    SendNci(WN::Nfc::Nci::DeactivationNotification(type, reason));
}

void PcscNfc::PollLoop() {
    using Clock = std::chrono::steady_clock;
    auto nextConnectAttempt = Clock::now();
    auto nextReaderPoll = Clock::now();
    auto retryDelay = std::chrono::milliseconds(500);
    auto nextActivationAttempt = Clock::now();
    bool bridgeConnected = false;
    unsigned consecutiveMisses = 0;
    constexpr unsigned kMissesBeforeTargetLoss = 3;

    while (!mStopPoll.load()) {
        const auto now = Clock::now();

        // ADB reverse availability is independent of NFC initialization.
        if (!bridgeConnected && now >= nextConnectAttempt) {
            bridgeConnected = StartBridge();
            if (bridgeConnected) {
                retryDelay = std::chrono::milliseconds(500);
                nextReaderPoll = Clock::now();
                nextConnectAttempt = Clock::now() + std::chrono::seconds(1);
                consecutiveMisses = 0;
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "Native NFC bridge connected; recovery active");
            } else {
                nextConnectAttempt = Clock::now() + retryDelay;
                retryDelay = std::min(retryDelay * 2, std::chrono::milliseconds(5000));
            }
        }

        const bool discovery = mDiscoveryActive.load() && mPollingEnabled.load() &&
                              !mTargetAnnounced.load() && !mActivated.load();
        if (bridgeConnected && now >= nextReaderPoll) {
            // A deactivation can release the PN532 target while this poll is in flight.
            // Its generation makes any snapshot from the old RF session unusable.
            const auto inventoryGeneration = mInventoryGeneration.load();
            bool observedPresent = false;
            if (!PollReaderState(observedPresent, discovery)) {
                bridgeConnected = false;
                consecutiveMisses = 0;
                retryDelay = std::chrono::milliseconds(500);
                nextConnectAttempt = Clock::now() + retryDelay;
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "Native NFC bridge lost; reconnecting");
            } else {
                bool inventorySnapshotValid =
                    mInventoryGeneration.load() == inventoryGeneration;
                if (!inventorySnapshotValid) {
                    observedPresent = false;
                    mCardReady = false;
                    consecutiveMisses = 0;
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    mTargets.clear();
                }
                if (observedPresent) {
                    consecutiveMisses = 0;
                } else if (mCardReady.load() &&
                           ++consecutiveMisses >= kMissesBeforeTargetLoss) {
                    consecutiveMisses = 0;
                    if (mCardReady.exchange(false)) {
                        {
                            std::lock_guard<std::mutex> stateLock(mStateMutex);
                            mTargets.clear();
                            
                        }
                        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                            "Native NFC inventory lost after %u consecutive misses",
                                            kMissesBeforeTargetLoss);
                    }
                }

                std::vector<WN::Nfc::Nci::NativeTarget> physicalTargets;
                std::vector<WN::Nfc::Nci::RfProtocolMapping> protocolMappings;
                {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    if (mCardReady.load()) physicalTargets = mTargets;
                    protocolMappings = mRfProtocolMappings;
                }
                // The release may have raced the copy above. Never use a local
                // positive snapshot once its RF-session generation has expired.
                if (mInventoryGeneration.load() != inventoryGeneration) {
                    physicalTargets.clear();
                    mCardReady = false;
                    mTargetAnnounced = false;
                    inventorySnapshotValid = false;
                }
                // Keep physical and NCI-visible inventories distinct. PN532
                // leaves its latest initialized Tg active, which may be ignored.
                const auto allPhysicalTargets = physicalTargets;
                std::vector<WN::Nfc::Nci::NativeTarget> isoDepTargets;
                for (const auto& target : allPhysicalTargets) {
                    if (WN::Nfc::Nci::IsNfcAIsoDepTarget(target))
                        isoDepTargets.push_back(target);
                }
                physicalTargets = isoDepTargets;

                auto sameInventory = [](const auto& left, const auto& right) {
                    if (left.size() != right.size()) return false;
                    for (std::size_t i = 0; i < left.size(); ++i) {
                        const auto& a = left[i]; const auto& b = right[i];
                        if (a.targetNumber != b.targetNumber || a.pollType != b.pollType ||
                            a.rawData != b.rawData || a.uid != b.uid ||
                            a.atqa != b.atqa || a.sak != b.sak || a.ats != b.ats) return false;
                    }
                    return true;
                };

                bool announced = mTargetAnnounced.load();
                std::vector<WN::Nfc::Nci::NativeTarget> previousInventory;
                if (announced) {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    previousInventory = mAdvertisedTargets;
                }
                if (discovery && !announced && !physicalTargets.empty()) {
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                        "PN532 inventory ready: physical=%zu NFC-A ISO-DEP=%zu (unsupported targets ignored)",
                                        allPhysicalTargets.size(), physicalTargets.size());
                }
                if (announced && !sameInventory(previousInventory, physicalTargets)) {
                    const bool wasActivated = mActivated.exchange(false);
                    mActiveRfInterface = 0;
                    mActiveProtocol = 0;
                    mActiveRfTechMode = 0;
                    mActiveTxBitRate = 0;
                    mActiveRxBitRate = 0;
                    const auto oldId = mActivatedTargetId.exchange(0);
                    mActivePn532TargetNumber = 0;
                    mTargetAnnounced = false;
                    mTargetSleepingMask = 0;
                    {
                        std::lock_guard<std::mutex> stateLock(mStateMutex);
                        mAdvertisedTargets.clear();
                    }
                    InvalidateApduSession();
                    if (wasActivated) SendDeactivation(0x03, 0x02);
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                        "PN532 inventory changed: old_NCI_id=%u old_count=%zu new_count=%zu; old activation withdrawn",
                                        oldId, previousInventory.size(), physicalTargets.size());
                    announced = false;
                }

                if (discovery && inventorySnapshotValid &&
                    mInventoryGeneration.load() == inventoryGeneration &&
                    !allPhysicalTargets.empty() && physicalTargets.empty()) {
                    // A PN532 RF target is not automatically an ISO-DEP endpoint.
                    // Release unsupported records instead of advertising phantom support.
                    const bool released = ControlTarget(0, 0);
                    if (released) {
                        mInventoryGeneration.fetch_add(1);
                        mCardReady = false;
                        mActivePn532TargetNumber = 0;
                        std::lock_guard<std::mutex> stateLock(mStateMutex);
                        mTargets.clear();
                    }
                    __android_log_print(
                        released ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, LOG_TAG,
                        "Ignored PN532 inventory with no NFC-A ISO-DEP target; release=%u physical=%zu",
                        released ? 1u : 0u, allPhysicalTargets.size());
                }

                if (discovery && inventorySnapshotValid &&
                    mInventoryGeneration.load() == inventoryGeneration &&
                    now >= nextActivationAttempt &&
                    !physicalTargets.empty() && !announced &&
                    !mTargetAnnounced.exchange(true)) {
                    // NCI 1.0 RFST_DISCOVERY has two distinct outcomes:
                    //   * one endpoint + one protocol: NFCC performs activation and
                    //     sends RF_INTF_ACTIVATED_NTF directly (no RF_DISCOVER_NTF);
                    //   * multiple endpoints/protocols: send MORE/LAST discovery NTFs
                    //     and wait for RF_DISCOVER_SELECT_CMD from the DH.
                    if (physicalTargets.size() == 1) {
                        const auto& target = physicalTargets.front();
                        std::uint8_t protocol = 0;
                        std::uint8_t rfInterface = 0;
                        const bool resolved =
                            WN::Nfc::Nci::ResolveTargetProtocolInterface(
                                target, protocolMappings, protocol, rfInterface);
                        const std::uint8_t pn532ActiveTarget =
                            allPhysicalTargets.empty() ? 0 : allPhysicalTargets.back().targetNumber;
                        {
                            std::lock_guard<std::mutex> stateLock(mStateMutex);
                            mAdvertisedTargets.assign(1, target);
                        }
                        // One NCI-visible endpoint can be sleeping behind an
                        // ignored physical target. Select it before direct activation.
                        bool pn532Selected = resolved;
                        if (pn532Selected && pn532ActiveTarget != 0 &&
                            pn532ActiveTarget != target.targetNumber) {
                            mActivePn532TargetNumber = pn532ActiveTarget;
                            pn532Selected = ControlTarget(pn532ActiveTarget, 1);
                            if (pn532Selected) {
                                mActivePn532TargetNumber = 0;
                                pn532Selected = ControlTarget(target.targetNumber, 4);
                            }
                        }
                        if (pn532Selected) mTargetSleepingMask = 0;
                        const auto activation = pn532Selected
                            ? WN::Nfc::Nci::TargetActivatedNotification(
                                  target, 1, protocol, rfInterface)
                            : std::vector<std::uint8_t>{};
                        if (!activation.empty()) {
                            InvalidateApduSession();
                            mActivatedTargetId = 1;
                            mActivePn532TargetNumber = target.targetNumber;
                            mActiveRfInterface = rfInterface;
                            mActiveProtocol = protocol;
                            mActiveRfTechMode =
                                (target.pollType == 0x03 || target.pollType == 0x23)
                                    ? WN::Nfc::Nci::kRfTechModePollB
                                    : (target.pollType == 0x11 || target.pollType == 0x12)
                                        ? WN::Nfc::Nci::kRfTechModePollF
                                        : WN::Nfc::Nci::kRfTechModePollA;
                            mActiveTxBitRate = target.pollType == 0x12 ? 0x02 :
                                target.pollType == 0x11 ? 0x01 : 0x00;
                            mActiveRxBitRate = mActiveTxBitRate.load();
                            mActivated = true;
                            SendNci(activation);
                            __android_log_print(
                                ANDROID_LOG_INFO, LOG_TAG,
                                "NCI single-target auto-activation: PN532_Tg=%u pollType=0x%02X protocol=0x%02X interface=0x%02X UID=%s ATS=%zu; RF_INTF_ACTIVATED_NTF sent without RF_DISCOVER_NTF/RF_DISCOVER_SELECT_CMD",
                                target.targetNumber, target.pollType, protocol, rfInterface,
                                FormatBytes(target.uid).c_str(), target.ats.size());
                        } else {
                            {
                                std::lock_guard<std::mutex> stateLock(mStateMutex);
                                // Retain the observed inventory even on activation failure so
                                // the same failed endpoint does not trigger an error every poll.
                                mAdvertisedTargets.assign(1, target);
                            }
                            // A failed activation is not an announced NCI target.
                            // Release the guard and cached advertisement so PollLoop can
                            // inventory again; throttle retries to avoid an error-notification
                            // storm while the same physical target remains present.
                            {
                                std::lock_guard<std::mutex> stateLock(mStateMutex);
                                mAdvertisedTargets.clear();
                            }
                            const bool announcementReleased =
                                WN::Nfc::Nci::ResetAnnouncementAfterActivationFailure(mTargetAnnounced);
                            nextActivationAttempt = Clock::now() + std::chrono::seconds(1);
                            SendNci(WN::Nfc::Nci::CoreGenericErrorNotification(
                                WN::Nfc::Nci::kStatusActivationFailed));
                            __android_log_print(
                                ANDROID_LOG_ERROR, LOG_TAG,
                                "NCI single-target activation failed: PN532_Tg=%u pollType=0x%02X resolved=%u ATS=%zu; sent CORE_GENERIC_ERROR_NTF DISCOVERY_TARGET_ACTIVATION_FAILED; announcement_guard_released=%u; retry scheduled",
                                target.targetNumber, target.pollType, resolved ? 1u : 0u,
                                target.ats.size(), announcementReleased ? 1u : 0u);
                        }
                    } else {
                        std::vector<WN::Nfc::Nci::NativeTarget> mappedTargets;
                        std::vector<std::vector<std::uint8_t>> notifications;
                        mappedTargets.reserve(physicalTargets.size());
                        notifications.reserve(physicalTargets.size());
                        for (const auto& target : physicalTargets) {
                            const auto discoveryId =
                                static_cast<std::uint8_t>(mappedTargets.size() + 1);
                            auto notification =
                                WN::Nfc::Nci::Pn532DiscoveryNotificationForTarget(
                                    target, discoveryId, WN::Nfc::Nci::kDiscoverNtfMore);
                            if (notification.empty()) {
                                __android_log_print(
                                    ANDROID_LOG_WARN, LOG_TAG,
                                    "PN532 target retained but not NCI-encodable in multi-target batch: Tg=%u pollType=0x%02X raw=%zu bytes",
                                    target.targetNumber, target.pollType, target.rawData.size());
                                continue;
                            }
                            mappedTargets.push_back(target);
                            notifications.push_back(std::move(notification));
                        }
                        {
                            std::lock_guard<std::mutex> stateLock(mStateMutex);
                            mAdvertisedTargets = mappedTargets;
                        }
                        // PN532 InAutoPoll leaves the latest initialized target
                        // active and puts every earlier target into HALT/SLEEP.
                        // Track this physical state before exposing NCI IDs.
                        const std::uint8_t pn532ActiveTarget =
                            allPhysicalTargets.empty() ? 0 : allPhysicalTargets.back().targetNumber;
                        mTargetSleepingMask =
                            WN::Nfc::Nci::BuildPn532SleepingTargetMask(
                                mappedTargets, pn532ActiveTarget);
                        mActivePn532TargetNumber = pn532ActiveTarget;
                        if (notifications.empty()) {
                            mTargetAnnounced = false;
                            const bool released = pn532ActiveTarget == 0 ||
                                ControlTarget(0, 0);
                            if (released) mActivePn532TargetNumber = 0;
                            else __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "unsupported PN532 inventory could not be released; retaining Tg=%u for cleanup",
                                pn532ActiveTarget);
                            mTargetSleepingMask = 0;
                            __android_log_print(
                                ANDROID_LOG_ERROR, LOG_TAG,
                                "NCI multi-target discovery withheld: no physical target has a supported NCI discovery encoder");
                        } else {
                            notifications.back().back() =
                                WN::Nfc::Nci::kDiscoverNtfLast;
                            for (std::size_t i = 0; i < notifications.size(); ++i) {
                                const auto& target = mappedTargets[i];
                                SendNci(std::move(notifications[i]));
                                __android_log_print(
                                    ANDROID_LOG_INFO, LOG_TAG,
                                    "NCI multi-target discovery result: NCI_id=%zu PN532_Tg=%u pollType=0x%02X raw=%zu bytes",
                                    i + 1, target.targetNumber, target.pollType,
                                    target.rawData.size());
                            }
                        }
                    }
                } else if (discovery && physicalTargets.empty() && mTargetAnnounced.exchange(false)) {
                    const bool wasActivated = mActivated.exchange(false);
                    mActiveRfInterface = 0;
                    mActiveProtocol = 0;
                    mActiveRfTechMode = 0;
                    mActiveTxBitRate = 0;
                    mActiveRxBitRate = 0;
                    mActivatedTargetId = 0;
                    mActivePn532TargetNumber = 0;
                    mTargetSleepingMask = 0;
                    {
                        std::lock_guard<std::mutex> stateLock(mStateMutex);
                        mAdvertisedTargets.clear();
                    }
                    InvalidateApduSession();
                    if (wasActivated) SendDeactivation(0x03, 0x02);
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                        "PN532 physical inventory is empty; discovery withdrawn");
                }
            }
            nextReaderPoll = Clock::now() +
                (discovery ? std::chrono::milliseconds(350) : std::chrono::seconds(1));
        } else if (!bridgeConnected && mTargetAnnounced.exchange(false)) {
            const bool wasActivated = mActivated.exchange(false);
            mActiveRfInterface = 0;
            mActiveProtocol = 0;
            mActiveRfTechMode = 0;
            mActiveTxBitRate = 0;
            mActiveRxBitRate = 0;
            mTargetSleepingMask = 0;
            mActivatedTargetId = 0;
            mActivePn532TargetNumber = 0;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mAdvertisedTargets.clear();
            }
            InvalidateApduSession();
            if (wasActivated) SendDeactivation(0x03, 0x02);
        }

        std::this_thread::sleep_for(std::chrono::milliseconds(50));
    }
}
void PcscNfc::NciLoop() {
    while (true) {
        std::vector<std::uint8_t> data;
        {
            std::unique_lock<std::mutex> lock(mNciQueueMutex);
            mNciQueueCondition.wait(lock, [this] {
                return mStopNci.load() || !mNciQueue.empty();
            });
            if (mStopNci.load()) return;
            data = std::move(mNciQueue.front());
            mNciQueue.pop_front();
        }

        PacketView packet;
        if (!WN::Nfc::Nci::Parse(data, packet)) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "NCI worker discarded malformed queued packet (%zu bytes)",
                                data.size());
            continue;
        }
        if (packet.messageType == WN::Nfc::Nci::kMessageCommand) {
            HandleCommand(packet);
        } else {
            HandleData(packet);
        }
    }
}

bool PcscNfc::StopSession(bool notifyClient) {
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        if (!mOpened) return false;
        mOpened = false;
    }

    mStopPoll = true;
    mStopNci = true;
    {
        std::lock_guard<std::mutex> lock(mNciQueueMutex);
        mNciQueue.clear();
    }
    mNciQueueCondition.notify_all();
    mStopApdu = true;
    {
        std::lock_guard<std::mutex> lock(mApduQueueMutex);
        mApduQueue.clear();
    }
    mApduQueueCondition.notify_all();
    mDiscoveryActive = false;
    mPollingEnabled = false;
    mTargetAnnounced = false;
    mTargetSleepingMask = 0;


    mActivatedTargetId = 0;
    mActivated = false;
    mActiveRfInterface = 0;
    mActiveProtocol = 0;
    mActiveRfTechMode = 0;
    mActiveTxBitRate = 0;
    mActiveRxBitRate = 0;
    InvalidateApduSession();

    bool hadRfTargets = mActivePn532TargetNumber.load() != 0;
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        hadRfTargets = hadRfTargets || !mAdvertisedTargets.empty();
    }
    if (hadRfTargets && !ControlTarget(0, 0)) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "session cleanup: PN532 InRelease(all) failed; RF target may remain selected");
    }

    // Close/shutdown the transport before joining workers. Bounded receives let
    // an in-flight bridge read unwind instead of making close() wait forever.
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: stopping reader bridge");
    StopBridge();
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: reader bridge stopped");

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: waiting for poll thread");
    if (mPollThread.joinable()) mPollThread.join();
    if (mNciThread.joinable()) mNciThread.join();
    if (mApduThread.joinable()) mApduThread.join();
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: poll, NCI and APDU workers stopped");

    android::sp<INfcClientCallback> closingCallback;
    android::sp<INfcClientCallback11> closingCallback11;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        closingCallback = mCallback;
        closingCallback11 = mCallback11;
    }
    if (notifyClient) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "session cleanup: dispatching asynchronous CLOSE_CPLT");
        if (!SendEventAsync(closingCallback, closingCallback11,
                            NfcEvent::CLOSE_CPLT, NfcStatus::OK)) {
            __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                "session cleanup: could not queue CLOSE_CPLT callback");
        }
    } else {
        // This is stale-session recovery from inside open(). Never call back
        // synchronously here: JNI may be holding the same callback mutex.
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "session cleanup: stale session reset without CLOSE_CPLT callback");
    }

    if (closingCallback11) {
        (void)closingCallback11->unlinkToDeath(this);
    } else if (closingCallback) {
        (void)closingCallback->unlinkToDeath(this);
    }
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        mCallback = nullptr;
        mCallback11 = nullptr;
        mPendingData.Reset();
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup complete; notifyClient=%d", notifyClient ? 1 : 0);
    return true;
}

android::hardware::Return<NfcStatus> PcscNfc::open(
    const android::sp<INfcClientCallback>& clientCallback) {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "HIDL open() entry reached");
    return OpenSession(clientCallback, nullptr);
}

android::hardware::Return<NfcStatus> PcscNfc::open_1_1(
    const android::sp<INfcClientCallback11>& clientCallback) {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "HIDL open_1_1() entry reached");
    android::sp<INfcClientCallback> baseCallback = clientCallback;
    return OpenSession(baseCallback, clientCallback);
}

NfcStatus PcscNfc::OpenSession(
    const android::sp<INfcClientCallback>& clientCallback,
    const android::sp<INfcClientCallback11>& clientCallback11) {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "HIDL OpenSession entered; build=%s", kHalBuildId);
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "HIDL open session called; callback=%s callback11=%s",
                        clientCallback ? "present" : "null",
                        clientCallback11 ? "present" : "null");
    if (!clientCallback) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "open rejected: null callback");
        return NfcStatus::FAILED;
    }

    bool alreadyOpened = false;
    bool callbackChanged = true;
    android::sp<INfcClientCallback> previousCallback;
    android::sp<INfcClientCallback11> previousCallback11;
    std::uint64_t previousGeneration = 0;
    std::uint64_t callbackGeneration = 0;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        alreadyOpened = mOpened;
        previousCallback = mCallback;
        previousCallback11 = mCallback11;
        previousGeneration = mCallbackGeneration;
        callbackChanged = !alreadyOpened ||
            previousCallback != clientCallback ||
            previousCallback11 != clientCallback11;
        callbackGeneration = callbackChanged
            ? previousGeneration + 1
            : previousGeneration;
    }

    // NXP's reference HAL registers a death recipient on the active framework
    // callback. Do the same, using a generation cookie to reject stale death
    // notifications after Android restarts com.android.nfc and reopens the HAL.
    if (callbackChanged) {
        android::hardware::Return<bool> linked = clientCallback11
            ? clientCallback11->linkToDeath(this, callbackGeneration)
            : clientCallback->linkToDeath(this, callbackGeneration);
        if (!linked.isOk() || !static_cast<bool>(linked)) {
            __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                "open rejected: could not link HIDL callback death recipient");
            return NfcStatus::FAILED;
        }
    }

    if (alreadyOpened) {
        {
            std::lock_guard<std::mutex> lock(mStateMutex);
            mCallback = clientCallback;
            mCallback11 = clientCallback11;
            mCallbackGeneration = callbackGeneration;
            mPendingData.Reset();
        }
        mDiscoveryActive = false;
        mPollingEnabled = false;
        mTargetAnnounced = false;
        mTargetSleepingMask = 0;
        mActivatedTargetId = 0;
        mActivated = false;
    mActiveRfInterface = 0;
    mActiveProtocol = 0;
    mActiveRfTechMode = 0;
    mActiveTxBitRate = 0;
    mActiveRxBitRate = 0;
        InvalidateApduSession();
        {
            std::lock_guard<std::mutex> lock(mNciQueueMutex);
            mNciQueue.clear();
        }
        {
            std::lock_guard<std::mutex> lock(mApduQueueMutex);
            mApduQueue.clear();
        }
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "open retry on active virtual NFCC; preserving reader bridge and rebinding HIDL callback");
        if (!SendEventAsync(clientCallback, clientCallback11,
                            NfcEvent::OPEN_CPLT, NfcStatus::OK)) {
            {
                std::lock_guard<std::mutex> lock(mStateMutex);
                mCallback = previousCallback;
                mCallback11 = previousCallback11;
                mCallbackGeneration = previousGeneration;
            }
            if (callbackChanged) {
                if (clientCallback11) (void)clientCallback11->unlinkToDeath(this);
                else (void)clientCallback->unlinkToDeath(this);
            }
            return NfcStatus::FAILED;
        }
        if (callbackChanged) {
            if (previousCallback11) (void)previousCallback11->unlinkToDeath(this);
            else if (previousCallback) (void)previousCallback->unlinkToDeath(this);
        }
        return NfcStatus::OK;
    }

    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        mCallback = clientCallback;
        mCallback11 = clientCallback11;
        mCallbackGeneration = callbackGeneration;
    }

    mStopPoll = false;
    mStopNci = false;
    mStopApdu = false;

    // Do not make framework startup depend on USB/ADB being ready. The poll
    // worker owns bridge connection/reconnection and will attach as soon as
    // the host creates the localabstract:nfc-pcsc reverse endpoint.
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        mOpened = true;
        mPendingData.Reset();
    }
    mDiscoveryActive = false;
    mPollingEnabled = false;
    mTargetAnnounced = false;
    mTargetSleepingMask = 0;
    mActivatedTargetId = 0;
    mActivated = false;
    mActiveRfInterface = 0;
    mActiveProtocol = 0;
    mActiveRfTechMode = 0;
    mActiveTxBitRate = 0;
    mActiveRxBitRate = 0;
    mPollThread = std::thread(&PcscNfc::PollLoop, this);
    mNciThread = std::thread(&PcscNfc::NciLoop, this);
    mApduThread = std::thread(&PcscNfc::ApduLoop, this);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "open initialized; queueing asynchronous HIDL OPEN_CPLT");
    if (!SendEventAsync(clientCallback, clientCallback11,
                        NfcEvent::OPEN_CPLT, NfcStatus::OK)) {
        // Never fall back to a synchronous callback: JNI may hold the same
        // callback mutex while waiting for OPEN_CPLT. Roll back this session.
        mStopPoll = true;
        mStopNci = true;
        mNciQueueCondition.notify_all();
        mStopApdu = true;
        mApduQueueCondition.notify_all();
        StopBridge();
        if (mPollThread.joinable()) mPollThread.join();
        if (mNciThread.joinable()) mNciThread.join();
        if (mApduThread.joinable()) mApduThread.join();
        if (clientCallback11) (void)clientCallback11->unlinkToDeath(this);
        else (void)clientCallback->unlinkToDeath(this);
        {
            std::lock_guard<std::mutex> lock(mStateMutex);
            mOpened = false;
            mCallback = nullptr;
            mCallback11 = nullptr;
            mPendingData.Reset();
        }
        return NfcStatus::FAILED;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "open returning HIDL success; OPEN_CPLT is asynchronous");
    return NfcStatus::OK;
}

void PcscNfc::serviceDied(
    std::uint64_t cookie,
    const android::wp<android::hidl::base::V1_0::IBase>& /*who*/) {
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        if (!mOpened || cookie != mCallbackGeneration) {
            __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                                "ignoring stale HIDL callback death: cookie=%llu active=%llu opened=%d",
                                static_cast<unsigned long long>(cookie),
                                static_cast<unsigned long long>(mCallbackGeneration),
                                mOpened ? 1 : 0);
            return;
        }
    }
    __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                        "framework HIDL callback died; stopping NFC session without callback");
    (void)StopSession(false);
}

android::hardware::Return<NfcStatus> PcscNfc::close() {
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "HIDL close() BEGIN");
    if (!StopSession(true)) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "HIDL close() called while HAL is not open");
        return NfcStatus::FAILED;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "HIDL close() completed");
    return NfcStatus::OK;
}

android::hardware::Return<NfcStatus> PcscNfc::closeForPowerOffCase() {
    // This virtual NFCC has no off-host routing or power-off card support.
    // HIDL requires this method to behave like close() when that feature is absent.
    return close();
}

android::hardware::Return<NfcStatus> PcscNfc::coreInitialized(
    const hidl_vec<std::uint8_t>& data) {
    (void)data;  // The software NCI controller has no vendor firmware payload.
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "HIDL coreInitialized() BEGIN");
    if (!IsOpened()) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "coreInitialized rejected: HAL is not open");
        return NfcStatus::FAILED;
    }
    android::sp<INfcClientCallback> callback;
    android::sp<INfcClientCallback11> callback11;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        callback = mCallback;
        callback11 = mCallback11;
    }
    if (!SendEventAsync(callback, callback11,
                        NfcEvent::POST_INIT_CPLT, NfcStatus::OK)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "coreInitialized failed: could not queue POST_INIT_CPLT");
        return NfcStatus::FAILED;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "coreInitialized completed; POST_INIT_CPLT dispatched asynchronously");
    return NfcStatus::OK;
}

android::hardware::Return<void> PcscNfc::factoryReset() {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "factoryReset(): no persistent controller state to clear");
    return android::hardware::Void();
}

android::hardware::Return<void> PcscNfc::getConfig(getConfig_cb callback) {
    NfcConfig config{};
    // The virtual controller exposes passive Type-A and Type-B ISO-DEP targets.
    // Match AOSP/NXP HIDL 1.1 config semantics: unsupported proprietary fields
    // are UNSUPPORTED_CONFIG (0xFF), and host/off-host routing stays at zero.
    constexpr std::uint8_t kUnsupported = 0xFF;
    config.nfaProprietaryCfg.protocol18092Active = kUnsupported;
    config.nfaProprietaryCfg.protocolBPrime = kUnsupported;
    config.nfaProprietaryCfg.protocolDual = kUnsupported;
    config.nfaProprietaryCfg.protocol15693 = kUnsupported;
    config.nfaProprietaryCfg.protocolKovio = kUnsupported;
    config.nfaProprietaryCfg.protocolMifare = kUnsupported;
    config.nfaProprietaryCfg.discoveryPollKovio = kUnsupported;
    config.nfaProprietaryCfg.discoveryPollBPrime = kUnsupported;
    config.nfaProprietaryCfg.discoveryListenBPrime = kUnsupported;
    config.nfaPollBailOutMode = true;
    config.maxIsoDepTransceiveLength = WN::Nfc::Nci::kMaxIsoDepTransceiveLength;
    config.presenceCheckAlgorithm = PresenceCheckAlgorithm::I_BLOCK;
    if (callback) {
        callback(config);
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "getConfig returned HIDL 1.1 config: pollBailOut=%d maxIsoDep=%u presenceCheck=%d",
                            config.nfaPollBailOutMode ? 1 : 0,
                            config.maxIsoDepTransceiveLength,
                            static_cast<int>(config.presenceCheckAlgorithm));
    } else {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "getConfig invoked without a HIDL callback");
    }
    return android::hardware::Void();
}

android::hardware::Return<void> PcscNfc::getConfig_1_2(getConfig_1_2_cb callback) {
    android::hardware::nfc::V1_2::NfcConfig config{};
    // HIDL 1.2 embeds the complete 1.1 config and adds explicit UICC/eSE routes.
    // This software target has no off-host element, so all added route IDs are 0.
    config.v1_1.nfaProprietaryCfg.protocol18092Active = 0xFF;
    config.v1_1.nfaProprietaryCfg.protocolBPrime = 0xFF;
    config.v1_1.nfaProprietaryCfg.protocolDual = 0xFF;
    config.v1_1.nfaProprietaryCfg.protocol15693 = 0xFF;
    config.v1_1.nfaProprietaryCfg.protocolKovio = 0xFF;
    config.v1_1.nfaProprietaryCfg.protocolMifare = 0xFF;
    config.v1_1.nfaProprietaryCfg.discoveryPollKovio = 0xFF;
    config.v1_1.nfaProprietaryCfg.discoveryPollBPrime = 0xFF;
    config.v1_1.nfaProprietaryCfg.discoveryListenBPrime = 0xFF;
    config.v1_1.nfaPollBailOutMode = true;
    config.v1_1.maxIsoDepTransceiveLength = WN::Nfc::Nci::kMaxIsoDepTransceiveLength;
    config.v1_1.presenceCheckAlgorithm = PresenceCheckAlgorithm::I_BLOCK;
    // No UICC/eSE routes are advertised; the default HIDL vectors stay empty.
    // HIDL 1.2 represents these routes as byte vectors, not scalar route IDs.
    config.defaultIsoDepRoute = 0;
    if (callback) {
        callback(config);
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "getConfig_1_2 returned: offHostUiccBytes=%zu offHostEseBytes=%zu defaultIsoDep=%u maxIsoDep=%u",
                            config.offHostRouteUicc.size(), config.offHostRouteEse.size(),
                            static_cast<unsigned>(config.defaultIsoDepRoute),
                            config.v1_1.maxIsoDepTransceiveLength);
    } else {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "getConfig_1_2 invoked without a HIDL callback");
    }
    return android::hardware::Void();
}

android::hardware::Return<NfcStatus> PcscNfc::powerCycle() {
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "HIDL powerCycle() BEGIN");
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    android::sp<INfcClientCallback> callback;
    android::sp<INfcClientCallback11> callback11;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        if (!mOpened || !mCallback) {
            __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                "powerCycle rejected: HAL is not open or callback is missing");
            return NfcStatus::FAILED;
        }
        callback = mCallback;
        callback11 = mCallback11;
        mPendingData.Reset();
    }
    {
        std::lock_guard<std::mutex> lock(mNciQueueMutex);
        mNciQueue.clear();
    }
    {
        std::lock_guard<std::mutex> lock(mApduQueueMutex);
        mApduQueue.clear();
    }
    // A virtual power cycle resets NFCC protocol state, not the physical PN532.
    // The framework will issue CORE_RESET/CORE_INIT again.
    mDiscoveryActive = false;
    mPollingEnabled = false;
    mTargetAnnounced = false;
    mTargetSleepingMask = 0;
    mActivatedTargetId = 0;
    mActivated = false;
    mActiveRfInterface = 0;
    mActiveProtocol = 0;
    mActiveRfTechMode = 0;
    mActiveTxBitRate = 0;
    mActiveRxBitRate = 0;
    if (!SendEventAsync(callback, callback11, NfcEvent::OPEN_CPLT, NfcStatus::OK)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "powerCycle failed: could not dispatch asynchronous OPEN_CPLT");
        return NfcStatus::FAILED;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "powerCycle complete; asynchronous OPEN_CPLT queued");
    return NfcStatus::OK;
}

android::hardware::Return<NfcStatus> PcscNfc::prediscover() {
    if (!IsOpened()) return NfcStatus::FAILED;
    // HIDL specifies FAILED to tell libnfc-nci to begin RF_DISCOVER immediately.
    // No vendor setup or asynchronous PRE_DISCOVER_CPLT is needed here.
    __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                        "prediscover(): no vendor setup required; continue immediately");
    return NfcStatus::FAILED;
}

android::hardware::Return<NfcStatus> PcscNfc::controlGranted() {
    if (!IsOpened()) return NfcStatus::FAILED;
    __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                        "controlGranted(): exclusive NCI control acknowledged");
    return NfcStatus::OK;
}

void PcscNfc::HandleCommand(const PacketView& packet) {
    using namespace WN::Nfc::Nci;
    if (packet.groupOrConnection == kCoreGroup) {
        switch (packet.opcode) {
        case kCoreReset: {
            if (packet.payload.size() != 1 || packet.payload[0] > 0x01) {
                SendNci(StatusResponse(kCoreGroup, packet.opcode, 0x02));
                return;
            }
            const bool resetConfig = packet.payload[0] == 0x01;

            // Stop queued/in-flight work first. The activation epoch prevents
            // an old RF exchange from delivering a response after re-init.
            InvalidateApduSession();

            // Release all PN532 logical targets before forgetting their Tg
            // identities. A failed best-effort release is logged, never hidden.
            std::vector<std::uint8_t> targetsToRelease;
            const std::uint8_t activeTarget = mActivePn532TargetNumber.load();
            if (activeTarget != 0) targetsToRelease.push_back(activeTarget);
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                for (const auto& target : mAdvertisedTargets) {
                    if (target.targetNumber != 0 &&
                        std::find(targetsToRelease.begin(), targetsToRelease.end(),
                                  target.targetNumber) == targetsToRelease.end())
                        targetsToRelease.push_back(target.targetNumber);
                }
            }
            const bool resetReleaseOk =
                targetsToRelease.empty() || ControlTarget(0, 0);
            if (!resetReleaseOk) {
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "CORE_RESET: PN532 InRelease(all) failed for %zu retained target(s)",
                                    targetsToRelease.size());
            }

            mDiscoveryActive = false;
            mPollingEnabled = false;
            mTargetAnnounced = false;
            mTargetSleepingMask = 0;
            mActivatedTargetId = 0;
            mActivePn532TargetNumber = resetReleaseOk ? 0 :
                (activeTarget != 0 ? activeTarget : targetsToRelease.front());
            mActivated = false;
            mActiveRfInterface = 0;
            mActiveProtocol = 0;
            mActiveRfTechMode = 0;
            mActiveTxBitRate = 0;
            mActiveRxBitRate = 0;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mPendingListenRoutingTable.clear();
                mAdvertisedTargets.clear();
                mPn532PollProfile.clear();
                if (resetConfig) {
                    // NCI Reset Type 0 keeps RF configuration, including the
                    // committed Listen Routing Table. Reset Type 1 clears it.
                    mListenRoutingTable.clear();
                    mConfigParameters = {
                        {0x00, {0xE8, 0x03}},  // TOTAL_DURATION: 1000 ms
                        {0x01, {0x02}},       // CON_DEVICE_LIMIT: two PN532 AutoPoll targets (read-only)
                        {0x08, {0x00}},       // PA_BAIL_OUT: no early bail-out
                        {0x10, {0x00}},       // PB_AFI: all application families
                        {0x11, {0x00}},       // PB_BAIL_OUT: no early bail-out
                        {0x12, {0x00}},       // PB_ATTRIB_PARAM1: PN532 default ATTRIB parameter (read-only)
                        {0x13, {0x00}},       // PB_SENSB_REQ_PARAM: no advanced features
                        {0x18, {0x01}},       // PF_BIT_RATE: 212 kbps (NCI 1.0 default)
                        {0x19, {0x00}},       // PF_RC_CODE: default SENSF_REQ request code
                        {0x20, {}},           // PB_H_INFO: empty higher-layer INF
                        {0x21, {0x00}},       // PI_BIT_RATE: 106 kbps
                        {0x22, {0x00}},       // PA_ADV_FEAT: no advanced features
                        {0x28, {0x00}},       // PN_NFC_DEP_SPEED: highest available rate
                        {0x29, {}},           // PN_ATR_REQ_GEN_BYTES: empty by default
                        {0x2A, {0x30}},       // PN_ATR_REQ_CONFIG: NCI 1.0 default
                        {0x4E, {0x00}},       // LF_T3T_MAX: no local Type-3 emulation IDs (read-only)
                        {0x80, {0x00}},       // RF_FIELD_INFO: disabled; field sensing is not implemented
                        {0x81, {0x00}},       // RF_NFCEE_ACTION: disabled; no NFCEEs are attached
                    };
                    mRfProtocolMappings.clear();
                    mRfProtocolMappingValid = true;
                    mEffectiveTotalDurationMs = 1000;
                }
            }
            SendNci(CoreResetResponse(resetConfig ? 0x01 : 0x00));
            return;
        }
        case kCoreInit:
            SendNci(CoreInitResponse());
            return;
        case kCoreSetConfig: {
            if (mDiscoveryActive.load()) {
                SendNci(StatusResponse(kCoreGroup, packet.opcode, 0x06)); // semantic error
                return;
            }
            // Temporary Android 12 startup compatibility: the PN532 backend
            // owns its RF configuration. Accept any well-formed NCI parameter
            // TLVs from the DH without applying controller settings. This lets
            // us test physical ISO-DEP discovery/APDUs before implementing
            // each optional NFCC configuration feature.
            if (packet.payload.empty()) {
                SendNci(StatusResponse(kCoreGroup, kCoreSetConfig, 0x02));
                return;
            }
            const std::size_t count = packet.payload[0];
            std::size_t offset = 1;
            for (std::size_t i = 0; i < count; ++i) {
                if (offset + 2 > packet.payload.size()) {
                    SendNci(StatusResponse(kCoreGroup, kCoreSetConfig, 0x02));
                    return;
                }
                ++offset; // parameter ID accepted, deliberately not applied
                const std::size_t length = packet.payload[offset++];
                if (length > 0xFB || offset + length > packet.payload.size()) {
                    SendNci(StatusResponse(kCoreGroup, kCoreSetConfig, 0x02));
                    return;
                }
                offset += length;
            }
            if (offset != packet.payload.size()) {
                SendNci(StatusResponse(kCoreGroup, kCoreSetConfig, 0x02));
                return;
            }
            const std::array<std::uint8_t, 2> response{0x00, 0x00};
            SendNci(Control(kMessageResponse, kCoreGroup, kCoreSetConfig, response));
            return;
        }
        case kCoreConnCreate: {
            // CORE_CONN_CREATE is only for dynamic NFCEE/loopback connections.
            // The static RF connection (ID 0) already exists; this controller
            // exposes no NFCEE or dynamic connection endpoint.
            if (packet.payload.size() < 4) {
                SendNci(StatusResponse(kCoreGroup, kCoreConnCreate,
                                       WN::Nfc::Nci::kStatusSyntaxError));
                return;
            }
            const std::size_t parameterCount = packet.payload[3];
            std::size_t offset = 4;
            for (std::size_t i = 0; i < parameterCount; ++i) {
                if (offset + 2 > packet.payload.size()) {
                    SendNci(StatusResponse(kCoreGroup, kCoreConnCreate,
                                           WN::Nfc::Nci::kStatusSyntaxError));
                    return;
                }
                const std::size_t length = packet.payload[offset + 1];
                offset += 2;
                if (offset + length > packet.payload.size()) {
                    SendNci(StatusResponse(kCoreGroup, kCoreConnCreate,
                                           WN::Nfc::Nci::kStatusSyntaxError));
                    return;
                }
                offset += length;
            }
            if (offset != packet.payload.size()) {
                SendNci(StatusResponse(kCoreGroup, kCoreConnCreate,
                                       WN::Nfc::Nci::kStatusSyntaxError));
                return;
            }
            SendNci(StatusResponse(kCoreGroup, kCoreConnCreate,
                                   WN::Nfc::Nci::kStatusRejected));
            return;
        }
        case kCoreConnClose:
            if (packet.payload.size() != 1) {
                SendNci(StatusResponse(kCoreGroup, kCoreConnClose, 0x02));
            } else {
                SendNci(StatusResponse(kCoreGroup, kCoreConnClose, 0x01));
            }
            return;
        case kCoreGetConfig: {
            if (packet.payload.empty() ||
                packet.payload.size() != static_cast<std::size_t>(packet.payload[0]) + 1) {
                SendNci(StatusResponse(kCoreGroup, kCoreGetConfig, 0x02));
                return;
            }

            std::vector<std::uint8_t> validParameters;
            std::vector<std::uint8_t> invalidParameters;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                for (std::size_t i = 1; i < packet.payload.size(); ++i) {
                    const std::uint8_t id = packet.payload[i];
                    // Android 12 queries LF_T3T_MAX during startup. Zero
                    // accurately reports that this reader has no NFC-F
                    // listen-mode identifier table.
                    if (id == 0x52) {
                        validParameters.insert(validParameters.end(), {id, 0x01, 0x00});
                        continue;
                    }
                    const auto found = mConfigParameters.find(id);
                    if (found == mConfigParameters.end()) {
                        invalidParameters.push_back(id);
                    } else {
                        validParameters.push_back(id);
                        validParameters.push_back(static_cast<std::uint8_t>(found->second.size()));
                        validParameters.insert(validParameters.end(),
                                               found->second.begin(), found->second.end());
                    }
                }
            }

            std::vector<std::uint8_t> response{
                invalidParameters.empty() ? static_cast<std::uint8_t>(0x00) :
                                            static_cast<std::uint8_t>(0x09),
                static_cast<std::uint8_t>(invalidParameters.empty() ?
                    packet.payload[0] : invalidParameters.size())};
            if (invalidParameters.empty()) {
                response.insert(response.end(), validParameters.begin(), validParameters.end());
            } else {
                for (const std::uint8_t id : invalidParameters) {
                    response.push_back(id);
                    response.push_back(0x00);
                }
            }
            SendNci(Control(kMessageResponse, kCoreGroup, kCoreGetConfig, response));
            return;
        }
        default:
            SendNci(StatusResponse(kCoreGroup, packet.opcode, 0x01));
            return;
        }
    }

    if (packet.groupOrConnection == kNfceeGroup) {
        switch (packet.opcode) {
        case kNfceeDiscover: {
            // This virtual NFCC has no embedded secure elements. Report a
            // successful discovery with zero NFCEEs, as AOSP expects.
            if (packet.payload.size() != 1 || packet.payload[0] > 0x01) {
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x02));
                return;
            }
            const std::array<std::uint8_t, 2> response{0x00, 0x00};
            SendNci(Control(kMessageResponse, kNfceeGroup, packet.opcode, response));
            return;
        }
        case kNfceeModeSet:
            if (packet.payload.size() != 2) {
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x02));
            } else {
                // No NFCEE IDs are present; reject mode changes explicitly.
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x01));
            }
            return;
        default:
            SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x08));
            return;
        }
    }

    if (packet.groupOrConnection == kRfGroup) {
        switch (packet.opcode) {
        case kRfDiscoverMap: {
            // NCI 1.0 RF_DISCOVER_MAP_CMD entries are (protocol, POLL/LISTEN flags,
            // interface). Commit atomically after validating every triple. This table
            // supplies the default interface; RF_DISCOVER_SELECT_CMD may override it.
            if (mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06));
                return;
            }
            if (packet.payload.empty() ||
                packet.payload.size() != 1 + static_cast<std::size_t>(packet.payload[0]) * 3) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusSyntaxError));
                return;
            }
            std::vector<WN::Nfc::Nci::RfProtocolMapping> mappings;
            if (!WN::Nfc::Nci::ParseRfProtocolMappings(packet.payload, mappings)) {
                // NCI 1.0 Table 42 requires STATUS_REJECTED and an invalid
                // mapping-table state after a rejected configuration.
                {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    mRfProtocolMappings.clear();
                    mRfProtocolMappingValid = false;
                }
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusRejected));
                return;
            }
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mRfProtocolMappings = std::move(mappings);
                mRfProtocolMappingValid = true;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            return;
        }
        case kRfT3tPolling: {
            WN::Nfc::Nci::T3tPollingParameters parameters{};
            if (!WN::Nfc::Nci::ParseT3tPollingParameters(packet.payload, parameters)) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusSyntaxError));
                return;
            }
            // NCI permits this command only in RFST_POLL_ACTIVE with the
            // poll-side Frame interface activated for PROTOCOL_T3T.
            if (!mActivated.load() ||
                mActiveRfInterface.load() != WN::Nfc::Nci::kRfInterfaceFrame ||
                mActiveProtocol.load() != WN::Nfc::Nci::kProtocolType3Tag) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusSemanticError));
                return; // NCI requires no T3T polling notification in this state.
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            // SENSF_REQ is LEN, CMD, then the four opaque bytes supplied by DH.
            // Queue it on the RF worker so the NCI command loop remains able to
            // process deactivation and other controller commands during RF I/O.
            std::vector<std::uint8_t> sensfRequest{
                0x06, 0x00, packet.payload[0], packet.payload[1],
                packet.payload[2], packet.payload[3]
            };
            bool queued = false;
            {
                std::lock_guard<std::mutex> lock(mApduQueueMutex);
                if (mApduQueue.size() < 32) {
                    mApduQueue.emplace_back(ApduWorkItem{
                        std::move(sensfRequest), mActivationEpoch.load(), true, true
                    });
                    queued = true;
                }
            }
            if (queued) {
                mApduQueueCondition.notify_one();
            } else {
                SendNci(WN::Nfc::Nci::T3tPollingNotification(std::span<const std::uint8_t>{}));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "RF_T3T_POLLING_CMD could not be queued: RF worker is full");
            }
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "RF_T3T_POLLING_CMD queued: system_code=0x%04X request=0x%02X tsn=0x%02X",
                                parameters.systemCode, parameters.requestCode,
                                parameters.timeSlotNumber);
            return;
        }
        case kRfParameterUpdate: {
            auto sendUpdateResponse = [this, &packet](
                std::uint8_t status, const std::vector<std::uint8_t>& invalidIds) {
                std::vector<std::uint8_t> response{
                    status, static_cast<std::uint8_t>(invalidIds.size())
                };
                response.insert(response.end(), invalidIds.begin(), invalidIds.end());
                SendNci(Control(kMessageResponse, kRfGroup, packet.opcode, response));
            };
            if (!mActivated.load() ||
                (mActiveRfInterface.load() != WN::Nfc::Nci::kRfInterfaceFrame &&
                 mActiveRfInterface.load() != WN::Nfc::Nci::kRfInterfaceIsoDep)) {
                sendUpdateResponse(WN::Nfc::Nci::kStatusSemanticError, {});
                return;
            }
            if (packet.payload.empty()) {
                sendUpdateResponse(WN::Nfc::Nci::kStatusSyntaxError, {});
                return;
            }
            const std::size_t count = packet.payload[0];
            std::size_t offset = 1;
            std::vector<std::uint8_t> invalidIds;
            std::array<bool, 4> seen{};
            for (std::size_t i = 0; i < count; ++i) {
                if (offset + 2 > packet.payload.size()) {
                    sendUpdateResponse(WN::Nfc::Nci::kStatusSyntaxError, {});
                    return;
                }
                const std::uint8_t id = packet.payload[offset++];
                const std::size_t length = packet.payload[offset++];
                if (offset + length > packet.payload.size()) {
                    sendUpdateResponse(WN::Nfc::Nci::kStatusSyntaxError, {});
                    return;
                }
                bool valid = length == 1 && id <= 3;
                if (valid) {
                    if (seen[id]) valid = false;
                    seen[id] = true;
                }
                if (valid) {
                    const std::uint8_t value = packet.payload[offset];
                    switch (id) {
                    case 0x00:
                        valid = value == mActiveRfTechMode.load();
                        break;
                    case 0x01:
                        valid = value == mActiveTxBitRate.load();
                        break;
                    case 0x02:
                        valid = value == mActiveRxBitRate.load();
                        break;
                    case 0x03:
                        // The PN532 backend supports the default NFC-B
                        // exchange timing only; do not claim arbitrary timing.
                        valid = mActiveRfTechMode.load() ==
                                    WN::Nfc::Nci::kRfTechModePollB && value == 0x00;
                        break;
                    default:
                        valid = false;
                        break;
                    }
                }
                if (!valid) invalidIds.push_back(id);
                offset += length;
            }
            if (offset != packet.payload.size()) {
                sendUpdateResponse(WN::Nfc::Nci::kStatusSyntaxError, {});
                return;
            }
            sendUpdateResponse(invalidIds.empty() ? WN::Nfc::Nci::kStatusOk
                                                  : WN::Nfc::Nci::kStatusInvalidParam,
                               invalidIds);
            return;
        }
        case kRfSetListenModeRouting: {
            // Android configures default DH routes even in reader-only mode.
            // Retain the NCI table while refusing off-host NFCEE destinations.
            if (mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06));
                return;
            }
            if (packet.payload.size() < 2 || packet.payload[0] > 0x01) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            const std::size_t count = packet.payload[1];
            std::size_t offset = 2;
            std::vector<std::uint8_t> segment;
            for (std::size_t i = 0; i < count; ++i) {
                if (offset + 2 > packet.payload.size()) {
                    { std::lock_guard<std::mutex> lock(mStateMutex);
                      mListenRoutingTable.clear(); mPendingListenRoutingTable.clear(); }
                    SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02)); return;
                }
                const std::uint8_t type = packet.payload[offset++];
                const std::size_t length = packet.payload[offset++];
                if (offset + length > packet.payload.size()) {
                    std::lock_guard<std::mutex> lock(mStateMutex);
                    mListenRoutingTable.clear(); mPendingListenRoutingTable.clear();
                    SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02)); return;
                }
                const bool validLength =
                    ((type == 0x00 || type == 0x01) && length == 3) ||
                    (type == 0x02 && length >= 7 && length <= 18);
                if (!validLength || packet.payload[offset] != 0x00) {
                    { std::lock_guard<std::mutex> lock(mStateMutex);
                      mListenRoutingTable.clear(); mPendingListenRoutingTable.clear(); }
                    SendNci(StatusResponse(kRfGroup, packet.opcode,
                                           WN::Nfc::Nci::kStatusRejected)); return;
                }
                segment.push_back(type);
                segment.push_back(static_cast<std::uint8_t>(length));
                segment.insert(segment.end(),
                    packet.payload.begin() + static_cast<std::ptrdiff_t>(offset),
                    packet.payload.begin() + static_cast<std::ptrdiff_t>(offset + length));
                offset += length;
            }
            if (offset != packet.payload.size()) {
                { std::lock_guard<std::mutex> lock(mStateMutex);
                  mListenRoutingTable.clear(); mPendingListenRoutingTable.clear(); }
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02)); return;
            }
            std::uint8_t status = WN::Nfc::Nci::kStatusOk;
            {
                std::lock_guard<std::mutex> lock(mStateMutex);
                if (mPendingListenRoutingTable.size() + segment.size() > 0xFD) {
                    mListenRoutingTable.clear(); mPendingListenRoutingTable.clear();
                    status = WN::Nfc::Nci::kStatusRejected;
                } else {
                    mPendingListenRoutingTable.insert(mPendingListenRoutingTable.end(),
                                                       segment.begin(), segment.end());
                    if (packet.payload[0] == 0x00) {
                        mListenRoutingTable.swap(mPendingListenRoutingTable);
                        mPendingListenRoutingTable.clear();
                    }
                }
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode, status));
            return;
        }
        case kRfGetListenModeRouting: {
            if (!packet.payload.empty()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02)); return;
            }
            std::vector<std::uint8_t> routing;
            {
                std::lock_guard<std::mutex> lock(mStateMutex);
                routing = mListenRoutingTable;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            std::vector<std::uint8_t> notification{0x00, 0x00};
            std::size_t offset = 0;
            while (offset < routing.size()) {
                if (offset + 2 > routing.size()) return;
                const std::size_t length = routing[offset + 1];
                if (offset + 2 + length > routing.size() || notification[1] == 0xFF) return;
                notification[1]++;
                notification.insert(notification.end(),
                    routing.begin() + static_cast<std::ptrdiff_t>(offset),
                    routing.begin() + static_cast<std::ptrdiff_t>(offset + 2 + length));
                offset += 2 + length;
            }
            SendNci(Control(kMessageNotification, kRfGroup, packet.opcode, notification));
            return;
        }
        case kRfDiscover: {
            bool mappingValid = false;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mappingValid = mRfProtocolMappingValid;
            }
            if (!mappingValid) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusSemanticError));
                return;
            }
            if (packet.payload.empty()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            const std::size_t count = packet.payload[0];
            if (packet.payload.size() != 1 + count * 2) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusSyntaxError));
                return;
            }
            std::vector<WN::Nfc::Nci::RfDiscoveryConfiguration> configurations;
            if (!WN::Nfc::Nci::ParseRfDiscoveryConfigurations(packet.payload, configurations)) {
                // Unsupported listen/active technologies and RFU frequency values
                // are invalid parameters, not a successful no-op.
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusInvalidParam));
                return;
            }
            std::uint8_t fBitRate = 0x01;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                const auto configured = mConfigParameters.find(0x18);
                if (configured != mConfigParameters.end() && configured->second.size() == 1)
                    fBitRate = configured->second[0];
            }
            const auto pollProfile =
                WN::Nfc::Nci::BuildPn532PollProfile(configurations, fBitRate);
            if (pollProfile.empty()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusRejected));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "RF_DISCOVER_CMD rejected: no supported passive A/B/F poll technologies");
                return;
            }
            std::uint16_t totalDurationMs = 1000;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                const auto configured = mConfigParameters.find(0x00);
                if (configured != mConfigParameters.end() && configured->second.size() == 2) {
                    totalDurationMs = static_cast<std::uint16_t>(configured->second[0]) |
                        static_cast<std::uint16_t>(configured->second[1] << 8);
                }
            }
            // NCI 1.0 permits the NFCC to extend TOTAL_DURATION when it
            // cannot cover all configured poll technologies in the requested
            // period. PN532 InAutoPoll needs about 150 ms per technology.
            const std::uint32_t minimumDuration =
                static_cast<std::uint32_t>(pollProfile.size()) * 150u;
            const std::uint16_t effectiveDurationMs = static_cast<std::uint16_t>(
                std::max<std::uint32_t>(totalDurationMs, minimumDuration));
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mEffectiveTotalDurationMs = effectiveDurationMs;
            }
            if (effectiveDurationMs != totalDurationMs) {
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "Extending NCI TOTAL_DURATION from %u to %u ms for %zu PN532 poll technologies",
                                    totalDurationMs, effectiveDurationMs, pollProfile.size());
            }
            std::size_t knownTargets = 0;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                knownTargets = mTargets.size();
            }
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "RF_DISCOVER_CMD: configured_entries=%zu poll_requested=%u active=%u last_physical_inventory=%zu",
                                count, pollProfile.empty() ? 0u : 1u,
                                mDiscoveryActive.load() ? 1u : 0u, knownTargets);
            if (mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusDiscoveryAlreadyStarted));
                return;
            }
            bool stalePn532Targets = mActivePn532TargetNumber.load() != 0 ||
                mTargetSleepingMask.load() != 0;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                stalePn532Targets = stalePn532Targets || !mAdvertisedTargets.empty();
            }
            if (stalePn532Targets) {
                if (!ControlTarget(0, 0)) {
                    SendNci(StatusResponse(kRfGroup, packet.opcode,
                                           WN::Nfc::Nci::kStatusFailed));
                    __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                        "RF_DISCOVER_CMD refused: stale PN532 target context could not be released");
                    return;
                }
                mActivePn532TargetNumber = 0;
                mTargetSleepingMask = 0;
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mAdvertisedTargets.clear();
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            mTargetAnnounced = false;
            mTargetSleepingMask = 0;
            mActivatedTargetId = 0;
            mActivePn532TargetNumber = 0;
            mActivated = false;
    mActiveRfInterface = 0;
    mActiveProtocol = 0;
    mActiveRfTechMode = 0;
    mActiveTxBitRate = 0;
    mActiveRxBitRate = 0;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mAdvertisedTargets.clear();
            }
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mPn532PollProfile = pollProfile;
            }
            mPollingEnabled = !pollProfile.empty();
            mDiscoveryActive = true;
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "RF discovery started; PN532 poll profile entries=%zu (type/frequency pairs)",
                                pollProfile.size());
            return;
        }
        case kRfDiscoverSelect: {
            const std::uint8_t requestedId = packet.payload.empty() ? 0 : packet.payload[0];
            const std::uint8_t requestedProtocol = packet.payload.size() > 1 ? packet.payload[1] : 0;
            const std::uint8_t requestedInterface = packet.payload.size() > 2 ? packet.payload[2] : 0;
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "RF_DISCOVER_SELECT_CMD: nci_id=%u protocol=0x%02X interface=0x%02X payload=%zu discovery=%u announced=%u cardReady=%u activated=%u",
                                requestedId, requestedProtocol, requestedInterface, packet.payload.size(),
                                mDiscoveryActive.load() ? 1u : 0u, mTargetAnnounced.load() ? 1u : 0u,
                                mCardReady.load() ? 1u : 0u, mActivated.load() ? 1u : 0u);
            if (!mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06));
                return;
            }
            if (packet.payload.size() != 3) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusSyntaxError));
                return;
            }
            const bool isoDepSelection =
                requestedProtocol == WN::Nfc::Nci::kProtocolIsoDep &&
                requestedInterface == WN::Nfc::Nci::kRfInterfaceIsoDep;
            if (!isoDepSelection ||
                requestedId == 0 || !mTargetAnnounced.load() || !mCardReady.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x01));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "Rejected selection: protocol/interface pair is not a supported advertised endpoint");
                return;
            }
            if (mActivated.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06));
                return;
            }
            WN::Nfc::Nci::NativeTarget target{};
            std::size_t advertisedCount = 0;
            bool knownDiscoveryId = false;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                advertisedCount = mAdvertisedTargets.size();
                const std::size_t index = static_cast<std::size_t>(requestedId - 1);
                if (index < advertisedCount) {
                    target = mAdvertisedTargets[index];
                    knownDiscoveryId = true;
                }
            }
            // SendNci() takes mStateMutex to snapshot the HIDL callback. Never
            // invoke it while holding that mutex, including stale-ID errors.
            if (!knownDiscoveryId) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x01));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "Rejected unknown NCI discovery ID=%u (advertised=%zu)",
                                    requestedId, advertisedCount);
                return;
            }
            // NCI explicitly lets RF_DISCOVER_SELECT_CMD override the stored
            // default mapping. Validate the requested protocol/interface against
            // the physical endpoint and CORE_INIT capabilities, not the map entry.
            const bool targetSupported =
                isoDepSelection && WN::Nfc::Nci::IsNfcAIsoDepTarget(target);
            if (!targetSupported) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x01));
                __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                    "Discovery ID=%u no longer maps to a valid physical endpoint for interface=0x%02X",
                                    requestedId, requestedInterface);
                return;
            }
            // Keep the host-selected and NFCC-auto-activated paths on the
            // same physical-record encoder. The requested interface may override
            // the default mapping, but activation bytes must still come from the
            // actual PN532 ATS/ATTRIB_RES/technology record.
            const std::vector<std::uint8_t> activation =
                WN::Nfc::Nci::TargetActivatedNotification(
                    target, requestedId, requestedProtocol, requestedInterface);
            if (activation.empty()) {
                // RF_DISCOVER_SELECT_RSP reports acceptance of the selection
                // command. Activation failure is a separate CORE_GENERIC_ERROR_NTF.
                SendNci(StatusResponse(kRfGroup, packet.opcode));
                SendNci(WN::Nfc::Nci::CoreGenericErrorNotification(
                    WN::Nfc::Nci::kStatusActivationFailed));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "RF target activation failed: Tg=%u pollType=0x%02X interface=0x%02X ATS=%zu",
                                    target.targetNumber, target.pollType, requestedInterface,
                                    target.ats.size());
                return;
            }
            const auto selectedMask = static_cast<std::uint8_t>(1u << (requestedId - 1));
            const bool wasSleeping = (mTargetSleepingMask.load() & selectedMask) != 0;
            if (wasSleeping) {
                // InAutoPoll leaves the latest target active and earlier
                // targets in HALT/SLEEP. Deselect that active target before
                // selecting a different Tg, as PN532 UM0701-02 Fig. 78 requires.
                const std::uint8_t previousActiveTarget =
                    mActivePn532TargetNumber.load();
                if (previousActiveTarget != 0 &&
                    previousActiveTarget != target.targetNumber) {
                    if (!ControlTarget(previousActiveTarget, 1)) {
                        SendNci(StatusResponse(kRfGroup, packet.opcode));
                        SendNci(WN::Nfc::Nci::CoreGenericErrorNotification(
                            WN::Nfc::Nci::kStatusActivationFailed));
                        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                            "PN532 InDeselect failed for previous active Tg=%u",
                                            previousActiveTarget);
                        return;
                    }
                    mActivePn532TargetNumber = 0;
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    for (std::size_t index = 0; index < mAdvertisedTargets.size(); ++index) {
                        if (mAdvertisedTargets[index].targetNumber == previousActiveTarget) {
                            mTargetSleepingMask.fetch_or(static_cast<std::uint8_t>(1u << index));
                            break;
                        }
                    }
                }
                if (!ControlTarget(target.targetNumber, 4)) {
                    // NCI 1.0 requires selection failure to be reported through
                    // CORE_GENERIC_ERROR_NTF while remaining in W4_HOST_SELECT.
                    SendNci(StatusResponse(kRfGroup, packet.opcode));
                    SendNci(WN::Nfc::Nci::CoreGenericErrorNotification(
                        WN::Nfc::Nci::kStatusActivationFailed));
                    __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                        "PN532 InSelect failed for sleeping target Tg=%u; retained discovery entry",
                                        target.targetNumber);
                    return;
                }
                mTargetSleepingMask.fetch_and(static_cast<std::uint8_t>(~selectedMask));
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            InvalidateApduSession();
            mActivatedTargetId = requestedId;
            mActivePn532TargetNumber = target.targetNumber;
            mActiveRfInterface = requestedInterface;
            mActiveProtocol = requestedProtocol;
            const std::uint8_t activeTechMode =
                (target.pollType == 0x03 || target.pollType == 0x23)
                    ? WN::Nfc::Nci::kRfTechModePollB
                    : (target.pollType == 0x11 || target.pollType == 0x12)
                        ? WN::Nfc::Nci::kRfTechModePollF
                        : WN::Nfc::Nci::kRfTechModePollA;
            const std::uint8_t activeBitRate =
                target.pollType == 0x12 ? 0x02 :
                target.pollType == 0x11 ? 0x01 : 0x00;
            mActiveRfTechMode = activeTechMode;
            mActiveTxBitRate = activeBitRate;
            mActiveRxBitRate = activeBitRate;
            mActivated = true;
            SendNci(activation);
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "Selected NCI discovery ID=%u -> PN532 Tg=%u protocol=0x%02X interface=0x%02X UID=%s ATS=%zu; RF_INTF_ACTIVATED_NTF sent",
                                requestedId, target.targetNumber, requestedProtocol,
                                requestedInterface, FormatBytes(target.uid).c_str(),
                                target.ats.size());
            return;
        }
        case kRfDeactivate: {
            if (packet.payload.size() != 1) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            const std::uint8_t requestedType = packet.payload[0];
            const std::uint8_t activeId = mActivatedTargetId.load();
            const std::uint8_t targetNumber = mActivePn532TargetNumber.load();
            const std::uint8_t activeInterface = mActiveRfInterface.load();
            const std::uint8_t activeProtocol = mActiveProtocol.load();
            const bool wasActivated = mActivated.load();
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "RF_DEACTIVATE_CMD: type=%u discovery=%u announced=%u sleeping=0x%02X activated=%u activeNciId=%u activePn532Tg=%u interface=0x%02X protocol=0x%02X",
                                requestedType, mDiscoveryActive.load() ? 1u : 0u,
                                mTargetAnnounced.load() ? 1u : 0u,
                                mTargetSleepingMask.load(), wasActivated ? 1u : 0u,
                                activeId, targetNumber, activeInterface, activeProtocol);
            if (!mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06));
                return;
            }
            if (!wasActivated) {
                // NCI 1.0 RFST_DISCOVERY, RFST_W4_ALL_DISCOVERIES and
                // RFST_W4_HOST_SELECT all ignore Deactivation Type, stop
                // discovery and return to RFST_IDLE with only RSP (no NTF).
                std::vector<WN::Nfc::Nci::NativeTarget> retained;
                {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    retained = mAdvertisedTargets;
                }
                const bool hadTargets = !retained.empty() ||
                    mActivePn532TargetNumber.load() != 0;
                const bool released = !hadTargets || ControlTarget(0, 0);
                if (!released)
                    __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                        "RF_DEACTIVATE while waiting for host selection: InRelease(all) failed");
                if (released) mActivePn532TargetNumber = 0;
                SendNci(StatusResponse(kRfGroup, packet.opcode));
                mDiscoveryActive = false;
                mPollingEnabled = false;
                mTargetAnnounced = false;
                mTargetSleepingMask = 0;
                {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    mAdvertisedTargets.clear();
                }
                InvalidateApduSession();
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "RF_DEACTIVATE outside POLL_ACTIVE: stopped discovery, released retained PN532 targets, no NTF per NCI 1.0");
                return;
            }
            if (requestedType > 0x03) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x09));
                return;
            }

            // NCI 1.0 permits Poll Frame Sleep for Type-2/Type-3 targets,
            // Poll ISO-DEP Sleep (not Sleep_AF), and Poll NFC-DEP Sleep_AF
            // (not Sleep). Other combinations are rejected until their
            // technology-specific PN532 release path is implemented.
            if (!WN::Nfc::Nci::IsPollDeactivationSupported(
                    requestedType, activeProtocol, activeInterface)) {
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusRejected));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "RF_DEACTIVATE type=%u rejected for interface=0x%02X protocol=0x%02X per NCI 1.0",
                                    requestedType, activeInterface, activeProtocol);
                return;
            }

            // The bridge maps Sleep/Sleep_AF to PN532 InDeselect and Idle/
            // Discovery to InRelease. The PN532 selects the protocol-specific
            // RF procedure (ISO-DEP S(DESELECT), NFC-DEP DSL_REQ/RLS_REQ,
            // Type-A HLTA, or Type-B HLTB).
            bool protocolDeactivationOk =
                activeId != 0 && activeId <= 2 && targetNumber != 0;
            if (protocolDeactivationOk) {
                // Idle and Discovery release the complete PN532 inventory,
                // including targets left in HALT/SLEEP by a multi-target poll.
                protocolDeactivationOk =
                    (requestedType == 0x00 || requestedType == 0x03)
                        ? ControlTarget(0, 0)
                        : ControlTarget(targetNumber, requestedType);
            }

            const bool protocolFailure = !protocolDeactivationOk;
            const bool sleepFailure = protocolFailure &&
                (requestedType == 0x01 || requestedType == 0x02);
            if (protocolFailure && !sleepFailure) {
                // Do not report an Idle/Discovery transition when PN532 could
                // not complete InRelease. Keep the RF interface state intact.
                SendNci(StatusResponse(kRfGroup, packet.opcode,
                                       WN::Nfc::Nci::kStatusFailed));
                __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                    "PN532 InRelease failed for RF_DEACTIVATE type=%u; preserving active NCI state",
                                    requestedType);
                return;
            }

            // NCI 1.0 §7.3.2 requires a failed Sleep/Sleep_AF procedure to
            // fall back to Idle notification and RFST_IDLE, not a false Sleep.
            const std::uint8_t effectiveType =
                sleepFailure ? 0x00 : requestedType;
            const std::uint8_t reason =
                0x00; // The host issued RF_DEACTIVATE_CMD: reason is always DH_Request, even when Sleep falls back to Idle.

            // Do not carry the last-positive poll debounce cache across an
            // explicit transition that releases the PN532 target. Otherwise
            // a subsequent RF_DISCOVER_CMD can re-announce stale metadata
            // while the controller has no matching Tg, making InDeselect/
            // InSelect fail with PN532 status 0x27. Ordinary missed polls
            // remain debounced; only NCI Idle/Discovery force fresh inventory.
            if (!WN::Nfc::Nci::RetainsTargetAfterDeactivation(effectiveType)) {
                // Invalidate any poll snapshot that may already have been copied
                // out of mTargets before this explicit RF release completed.
                mInventoryGeneration.fetch_add(1);
                mCardReady = false;
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                mTargets.clear();
            }

            // Preserve the active target identity until the best-effort
            // InRelease fallback has been attempted.
            const bool fallbackReleaseOk =
                sleepFailure && ControlTarget(0, 0);

            mActivated = false;
            mActiveRfInterface = 0;
            mActiveProtocol = 0;
            mActiveRfTechMode = 0;
            mActiveTxBitRate = 0;
            mActiveRxBitRate = 0;
            (void)mActivatedTargetId.exchange(0);
            mActivePn532TargetNumber =
                sleepFailure && !fallbackReleaseOk ? targetNumber : 0;
            SendNci(StatusResponse(kRfGroup, packet.opcode));

            if (effectiveType == 0x00) {
                mDiscoveryActive = false;
                mTargetAnnounced = false;
                mTargetSleepingMask = 0;
                {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    mAdvertisedTargets.clear();
                }
                if (sleepFailure) {
                    __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                        "PN532 protocol deactivation failed; falling back to NCI IDLE");
                    // The best-effort InRelease fallback was attempted before
                    // clearing the active target identity.
                    __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                        "PN532 fallback InRelease after failed sleep success=%u",
                                        fallbackReleaseOk ? 1u : 0u);
                } else {
                    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                        "RF_DEACTIVATE IDLE: PN532 target released; discovery batch discarded");
                }
            } else if (effectiveType == 0x03) {
                mTargetAnnounced = false;
                mTargetSleepingMask = 0;
                {
                    std::lock_guard<std::mutex> stateLock(mStateMutex);
                    mAdvertisedTargets.clear();
                }
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "RF_DEACTIVATE DISCOVERY: PN532 target released; fresh inventory will be announced");
            } else {
                // Sleep keeps the greedy collection and RF Discovery ID valid.
                // Android can select this sleeping endpoint again; the select
                // path performs PN532 InSelect before sending activation NTF.
                mTargetSleepingMask.fetch_or(static_cast<std::uint8_t>(
                    1u << (activeId - 1)));
                mTargetAnnounced = true;
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "RF_DEACTIVATE SLEEP: target Tg=%u retained in PN532 and marked sleeping",
                                    targetNumber);
            }

            if (wasActivated) {
                InvalidateApduSession();
                SendDeactivation(effectiveType, reason);
            } else if (effectiveType == 0x00) {
                InvalidateApduSession();
            }
            return;
        }
        default:
            SendNci(StatusResponse(kRfGroup, packet.opcode, 0x01));
            return;
        }
    }

    if (packet.groupOrConnection == kProprietaryGroup && packet.opcode == kAndroidOid) {
        const std::uint8_t subOpcode = packet.payload.empty() ? 0x00 : packet.payload[0];
        if (subOpcode == kAndroidGetCaps && packet.payload.size() == 1) {
            // No Android-specific NFCC extensions are implemented. Report a
            // successful, empty capability list so Android does not infer
            // observe-mode, polling-frame, or exit-frame support.
            const std::array<std::uint8_t, 5> response{
                kAndroidGetCaps, 0x00, 0x00, 0x00, 0x00};
            SendNci(Control(kMessageResponse, kProprietaryGroup, kAndroidOid, response));
        } else if (subOpcode == 0x01 && packet.payload.size() == 2 &&
                   packet.payload[1] <= 0x01) {
            // Power-saving is a no-op for a software NFCC, but acknowledge the
            // Android extension so its synchronous command waiter can continue.
            const std::array<std::uint8_t, 2> response{subOpcode, 0x00};
            SendNci(Control(kMessageResponse, kProprietaryGroup, kAndroidOid, response));
        } else if (subOpcode == 0x02 && packet.payload.size() == 2) {
            // Passive observe mode is deliberately unsupported.
            const std::array<std::uint8_t, 2> response{subOpcode, 0x01};
            SendNci(Control(kMessageResponse, kProprietaryGroup, kAndroidOid, response));
        } else if (subOpcode == 0x04 && packet.payload.size() == 1) {
            const std::array<std::uint8_t, 3> response{subOpcode, 0x01, 0x00};
            SendNci(Control(kMessageResponse, kProprietaryGroup, kAndroidOid, response));
        } else {
            const std::array<std::uint8_t, 2> response{subOpcode, 0x09};
            SendNci(Control(kMessageResponse, kProprietaryGroup, kAndroidOid, response));
        }
        return;
    }

    if (packet.groupOrConnection == kNfceeGroup) {
        if (packet.opcode == kNfceeDiscover) {
            if (packet.payload.size() != 1) {
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x02));
                return;
            }
            if (packet.payload[0] > 0x01) {
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x09));
                return;
            }
            const std::array<std::uint8_t, 2> response{0x00, 0x00}; // no NFCEEs
            SendNci(Control(kMessageResponse, kNfceeGroup, packet.opcode, response));
            return;
        }
        if (packet.opcode == kNfceeModeSet) {
            if (packet.payload.size() != 2) {
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x02));
            } else {
                SendNci(StatusResponse(kNfceeGroup, packet.opcode, 0x01)); // no such NFCEE
            }
            return;
        }
    }

    SendNci(StatusResponse(packet.groupOrConnection, packet.opcode, 0x01));
}

void PcscNfc::HandleData(const PacketView& packet) {
    using namespace WN::Nfc::Nci;
    const auto activationEpoch = mActivationEpoch.load();
    const std::uint8_t activeInterface = mActiveRfInterface.load();
    if (!mActivated.load() || packet.groupOrConnection != 0 ||
        (activeInterface != kRfInterfaceIsoDep && activeInterface != kRfInterfaceFrame) ||
        activationEpoch != mActivationEpoch.load()) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "NCI DATA ignored: activated=%u conn=%u payload=%zu",
                            mActivated.load() ? 1u : 0u,
                            static_cast<unsigned>(packet.groupOrConnection),
                            packet.payload.size());
        return;
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "NCI DATA accepted: conn=%u pbf=%u payload=%zu",
                        static_cast<unsigned>(packet.groupOrConnection),
                        packet.moreFragments ? 1u : 0u, packet.payload.size());

    // Each accepted DATA packet consumes one host credit. Return it as soon as
    // this packet has been received and the receive buffer is reusable.
    SendNci(ConnectionCreditsNotification(packet.groupOrConnection, 1));

    const std::uint8_t activeId = mActivatedTargetId.load();
    if (activeId == 0 || mActivePn532TargetNumber.load() == 0) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "NCI DATA ignored for unknown discovery endpoint id=%u",
                            activeId);
        return;
    }

    std::vector<std::uint8_t> apdu;
    WN::Nfc::Nci::ReassemblyResult result;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        result = mPendingData.Append(packet, apdu);
    }
    if (result != WN::Nfc::Nci::ReassemblyResult::Incomplete &&
        result != WN::Nfc::Nci::ReassemblyResult::Complete) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "Discarded invalid or oversized NCI data chain; receive credit returned");
        if (activeInterface == kRfInterfaceIsoDep)
            SendNci(CoreInterfaceErrorNotification(kStatusRfProtocolError, 0));
        return;
    }

    if (result == WN::Nfc::Nci::ReassemblyResult::Incomplete) {
        __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                            "NCI DATA chain incomplete; awaiting next fragment");
        return;
    }
    const bool frameInterface = activeInterface == kRfInterfaceFrame;
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "NCI DATA %s reassembled: bytes=%zu",
                        frameInterface ? "Frame" : "ISO-DEP APDU", apdu.size());
    if (frameInterface && apdu.empty()) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "Empty Frame-interface DATA packet rejected with RF_FRAME_CORRUPTED status");
        const auto failurePayload = WN::Nfc::Nci::FrameDataPayload(
            std::span<const std::uint8_t>{},
            WN::Nfc::Nci::kStatusRfFrameCorrupted);
        for (auto& fragment : WN::Nfc::Nci::FragmentData(failurePayload, 0, 0x3E))
            SendNci(std::move(fragment));
        return;
    }
    if (!frameInterface && apdu.empty()) {
        __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                            "Empty NCI DATA payload: queueing ISO-DEP I_BLOCK presence check");
    }

    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(mApduQueueMutex);
        constexpr std::size_t kMaxQueuedApdus = 32;
        if (!mStopApdu.load() && mApduQueue.size() < kMaxQueuedApdus) {
            mApduQueue.emplace_back(ApduWorkItem{std::move(apdu), activationEpoch, frameInterface});
            queued = true;
        }
    }
    if (queued) {
        mApduQueueCondition.notify_one();
    } else if (!frameInterface) {
        // Queue exhaustion is an RF transport failure, not an APDU response.
        SendNci(WN::Nfc::Nci::CoreInterfaceErrorNotification(
            WN::Nfc::Nci::kStatusRfTransmissionError,
            packet.groupOrConnection));
    } else {
        const auto failurePayload = WN::Nfc::Nci::FrameDataPayload(
            std::span<const std::uint8_t>{},
            WN::Nfc::Nci::kStatusRfTransmissionError);
        for (auto& fragment : WN::Nfc::Nci::FragmentData(
                 failurePayload, packet.groupOrConnection, 0x3E))
            SendNci(std::move(fragment));
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "Frame-interface queue full; sent RF_TRANSMISSION_ERROR status");
    }
}

void PcscNfc::ApduLoop() {
    while (true) {
        ApduWorkItem work;
        {
            std::unique_lock<std::mutex> lock(mApduQueueMutex);
            mApduQueueCondition.wait(lock, [this] {
                return mStopApdu.load() || !mApduQueue.empty();
            });
            if (mStopApdu.load()) return;
            work = std::move(mApduQueue.front());
            mApduQueue.pop_front();
        }

        if (!mActivated.load() ||
            mActivatedTargetId.load() == 0 || mActivePn532TargetNumber.load() == 0 ||
            work.activationEpoch != mActivationEpoch.load()) {
            if (work.t3tPolling && !mStopApdu.load())
                SendNci(WN::Nfc::Nci::T3tPollingNotification({}));
            continue;
        }

        std::vector<std::uint8_t> response;
        const bool exchanged = work.frameInterface
            ? ExchangeFrame(work.command, response)
            : ExchangeApdu(work.command, response);
        if (work.t3tPolling) {
            std::span<const std::uint8_t> responseBytes;
            if (exchanged) responseBytes = response;
            SendNci(WN::Nfc::Nci::T3tPollingNotification(responseBytes));
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "T3T polling worker completed: exchange=%u response=%zu bytes",
                                exchanged ? 1u : 0u, response.size());
            continue;
        }
        if (!exchanged) {
            // An RF command can finish after Android has already deactivated
            // or selected another target. Never emit an interface error for
            // an obsolete activation epoch.
            if (mStopApdu.load() || !mActivated.load() ||
                work.activationEpoch != mActivationEpoch.load()) continue;
            if (work.frameInterface) {
                // NCI 1.0 §8.2.1.2 requires the trailing RF status octet on
                // every Frame-interface Data Message, including error-only
                // payloads. Frame failures are not CORE_INTERFACE_ERROR_NTF.
                const auto errorPayload = WN::Nfc::Nci::FrameDataPayload(
                    std::span<const std::uint8_t>{},
                    WN::Nfc::Nci::kStatusRfFrameCorrupted);
                for (auto& fragment : WN::Nfc::Nci::FragmentData(errorPayload, 0, 0x3E))
                    SendNci(std::move(fragment));
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "Raw Frame exchange failed: command=%zu bytes; sent RF_FRAME_CORRUPTED status",
                                    work.command.size());
                continue;
            }
            if (work.command.empty()) {
                // NCI 1.0 §8.3.2.4 requires an RF_TIMEOUT_ERROR notification
                // for a failed ISO-DEP presence-check I-Block. The DH decides
                // whether to deactivate; the NFCC remains in POLL_ACTIVE.
                __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                    "ISO-DEP I_BLOCK presence check timed out; sending CORE_INTERFACE_ERROR_NTF");
                SendNci(WN::Nfc::Nci::CoreInterfaceErrorNotification(
                    WN::Nfc::Nci::kStatusRfTimeoutError, 0));
                continue;
            }
            // Never synthesize an APDU status word for a failed RF exchange.
            // NCI reports transport failure on the active ISO-DEP connection.
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "APDU RF exchange failed: command=%zu bytes; sending RF_TRANSMISSION_ERROR",
                                work.command.size());
            SendNci(WN::Nfc::Nci::CoreInterfaceErrorNotification(
                WN::Nfc::Nci::kStatusRfTransmissionError, 0));
            continue;
        }

        if (work.frameInterface)
            response = WN::Nfc::Nci::FrameDataPayload(response,
                WN::Nfc::Nci::kStatusOk);

        // Never deliver a response from a previous RF activation into a new
        // connection that happens to reuse NCI connection ID zero.
        if (mStopApdu.load() || !mActivated.load() ||
            work.activationEpoch != mActivationEpoch.load()) continue;

        const std::size_t maxDataPayload = work.frameInterface
            ? 0x3E : WN::Nfc::Nci::kMaxDataPacketPayload;
        for (auto& fragment : WN::Nfc::Nci::FragmentData(
                 response, 0, maxDataPayload)) {
            SendNci(std::move(fragment));
        }
    }
}

android::hardware::Return<std::uint32_t> PcscNfc::write(
    const hidl_vec<std::uint8_t>& data) {
    // HIDL write() returns the number of bytes accepted, or zero on failure.
    // Log only the NCI header: DATA payloads may contain sensitive APDU material.
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "HIDL WRITE-ENTRY size=%zu nci=%02X %02X %02X",
                        data.size(), data.size() > 0 ? data[0] : 0,
                        data.size() > 1 ? data[1] : 0,
                        data.size() > 2 ? data[2] : 0);
    if (!IsOpened() || mStopNci.load()) return static_cast<std::uint32_t>(0);

    std::vector<std::uint8_t> bytes(data.begin(), data.end());
    PacketView packet;
    if (!WN::Nfc::Nci::Parse(bytes, packet)) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "HIDL write rejected malformed NCI packet (%zu bytes)", bytes.size());
        return static_cast<std::uint32_t>(0);
    }
    LogNciPacket("RX", bytes);
    {
        std::lock_guard<std::mutex> lock(mNciQueueMutex);
        constexpr std::size_t kMaxQueuedNciPackets = 64;
        if (mStopNci.load() || mNciQueue.size() >= kMaxQueuedNciPackets) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "HIDL write NCI queue unavailable/full; queued=%zu",
                                mNciQueue.size());
            return static_cast<std::uint32_t>(0);
        }
        mNciQueue.emplace_back(std::move(bytes));
    }
    mNciQueueCondition.notify_one();
    return static_cast<std::uint32_t>(data.size());
}

}  // namespace android::hardware::nfc::V1_2::implementation
