// WSA-Next © 2026 Marek Wesołowski
// A minimal NCI 1.0 controller that exposes the PC/SC contact card as a synthetic NFC-A
// ISO-DEP target. Card presence is discovered by read-only PC/SC polling; APDUs are sent
// to Windows only when the Android NFC stack submits an NCI data packet.
#define LOG_TAG "android.hardware.nfc-service.wsa"

#include "WsaNfc.h"

#include "Nci.h"
#include "Wire.h"

#include <android/log.h>
#include <errno.h>
#include <poll.h>
#include <sys/socket.h>
#include <linux/vm_sockets.h>
#include <unistd.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <cstdio>
#include <span>
#include <string>
#include <system_error>
#include <utility>

namespace aidl::android::hardware::nfc::wsa {
namespace {

using WN::Nfc::Nci::PacketView;
using WN::Nfc::Wire::Frame;
using WN::Nfc::Wire::Type;

constexpr std::uint32_t kBridgePort = 0x57534E46;  // "WSNF"
constexpr std::uint8_t kCoreSetConfig = 0x02;
constexpr std::uint8_t kCoreGetConfig = 0x03;
constexpr std::uint8_t kCoreConnCreate = 0x04;
constexpr std::uint8_t kCoreConnClose = 0x05;
constexpr std::uint8_t kRfSetListenModeRouting = 0x01;
constexpr std::uint8_t kRfGetListenModeRouting = 0x02;
constexpr std::uint8_t kRfT3tPolling = 0x08;
constexpr std::uint8_t kNfceeGroup = 0x02;
constexpr std::uint8_t kNfceeDiscover = 0x00;
constexpr std::uint8_t kNfceeModeSet = 0x01;
constexpr std::uint8_t kProprietaryGroup = 0x0F;
constexpr std::uint8_t kAndroidOid = 0x0C;
constexpr std::uint8_t kAndroidGetCaps = 0x00;

bool DecodeReaderState(const Frame& frame, bool& ready,
                       std::vector<std::uint8_t>& atr) {
    if (frame.type != Type::ReaderState || frame.payload.size() < 4) return false;
    const std::uint8_t state = frame.payload[0];
    if (state > 2) return false;
    const std::size_t atrLength =
        (static_cast<std::size_t>(frame.payload[2]) << 8) | frame.payload[3];
    const std::size_t expected = 4 + atrLength + (state == 2 ? 4 : 0);
    if (frame.payload.size() != expected) return false;

    ready = state == 1;
    atr.clear();
    if (ready) {
        atr.assign(frame.payload.begin() + 4,
                   frame.payload.begin() + static_cast<std::ptrdiff_t>(4 + atrLength));
    }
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

bool SendEventAsync(const std::shared_ptr<INfcClientCallback>& callback,
                    NfcEvent event, NfcStatus status) {
    try {
        // open() is called synchronously by JNI while DownloadFirmware() holds
        // the callback mutex. Dispatch on another thread so open() can return,
        // allowing JNI's condition wait to release that mutex.
        std::thread([callback, event, status] {
            const auto eventId = static_cast<int>(event);
            const auto statusId = static_cast<int>(status);
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "sendEvent async BEGIN event=%d status=%d callback=%p",
                                eventId, statusId, callback.get());
            const auto started = std::chrono::steady_clock::now();
            const auto result = callback->sendEvent(event, status);
            const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - started).count();
            if (!result.isOk()) {
                __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                    "sendEvent async Binder callback FAILED event=%d status=%d elapsed_ms=%lld: %s",
                                    eventId, statusId, static_cast<long long>(elapsed),
                                    result.getDescription().c_str());
            } else {
                __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                    "sendEvent async Binder callback RETURNED OK event=%d status=%d elapsed_ms=%lld",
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
        char bytes[3 * 32 + 1]{};
        const std::size_t count = std::min(packet.size(), std::size_t{32});
        std::size_t used = 0;
        for (std::size_t i = 0; i < count && used + 4 < sizeof(bytes); ++i) {
            const int n = std::snprintf(bytes + used, sizeof(bytes) - used,
                                        "%s%02X", i == 0 ? "" : " ", packet[i]);
            if (n <= 0) break;
            used += static_cast<std::size_t>(n);
        }
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "%s NCI CTRL mt=0x%02X gid=%u oid=0x%02X payload=%u bytes=[%s]%s",
                            direction, static_cast<unsigned>(messageType),
                            static_cast<unsigned>(groupOrConnection),
                            static_cast<unsigned>(opcode), static_cast<unsigned>(packet[2]),
                            bytes, packet.size() > count ? " ..." : "");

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

WsaNfc::~WsaNfc() {
    (void)close(NfcCloseType::DISABLE);
}

bool WsaNfc::IsOpened() {
    std::lock_guard<std::mutex> lock(mStateMutex);
    return mOpened;
}

bool WsaNfc::SendFrameLocked(Type type, std::span<const std::uint8_t> payload) {
    if (mBridgeFd < 0) return false;
    const auto bytes = WN::Nfc::Wire::Encode(type, payload);
    return !bytes.empty() && SendAll(mBridgeFd, bytes);
}

bool WsaNfc::ReceiveFrameLocked(Frame& frame, int timeoutMs) {
    if (mBridgeFd < 0) return false;
    std::array<std::uint8_t, WN::Nfc::Wire::kHeaderSize> header{};
    if (!ReceiveAll(mBridgeFd, header, timeoutMs)) return false;
    if (!std::equal(WN::Nfc::Wire::kMagic.begin(), WN::Nfc::Wire::kMagic.end(), header.begin()) ||
        header[4] != WN::Nfc::Wire::kVersion || header[5] < 1 || header[5] > 6) return false;

    const std::size_t length = (static_cast<std::size_t>(header[6]) << 24) |
                               (static_cast<std::size_t>(header[7]) << 16) |
                               (static_cast<std::size_t>(header[8]) << 8) |
                               static_cast<std::size_t>(header[9]);
    if (length > WN::Nfc::Wire::kMaxPayload) return false;

    frame.type = static_cast<Type>(header[5]);
    frame.payload.resize(length);
    return frame.payload.empty() || ReceiveAll(mBridgeFd, frame.payload, timeoutMs);
}

bool WsaNfc::StartBridge() {
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    if (mListenerFd >= 0) return true;

    const int fd = ::socket(AF_VSOCK, SOCK_STREAM | SOCK_CLOEXEC, 0);
    if (fd < 0) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "AF_VSOCK socket: %s", strerror(errno));
        return false;
    }

    sockaddr_vm address{};
    address.svm_family = AF_VSOCK;
    address.svm_cid = VMADDR_CID_ANY;
    address.svm_port = kBridgePort;
    if (::bind(fd, reinterpret_cast<sockaddr*>(&address), sizeof(address)) != 0 || ::listen(fd, 1) != 0) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "bind/listen on NFC vsock: %s", strerror(errno));
        ::close(fd);
        return false;
    }

    mListenerFd = fd;
    mAcceptThread = std::thread(&WsaNfc::AcceptLoop, this);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "Listening for Windows PC/SC bridge on vsock port 0x%08X", kBridgePort);
    return true;
}

void WsaNfc::DropBridgeLocked() {
    if (mBridgeFd >= 0) {
        (void)::shutdown(mBridgeFd, SHUT_RDWR);
        ::close(mBridgeFd);
        mBridgeFd = -1;
    }
    mCardReady = false;
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        mCardAtr.clear();
    }
}

void WsaNfc::AcceptLoop() {
    while (!mStopPoll.load()) {
        int listener = -1;
        {
            std::lock_guard<std::mutex> lock(mBridgeMutex);
            listener = mListenerFd;
        }
        if (listener < 0) return;

        pollfd descriptor{};
        descriptor.fd = listener;
        descriptor.events = POLLIN;
        const int polled = TEMP_FAILURE_RETRY(::poll(&descriptor, 1, 250));
        if (polled <= 0 || !(descriptor.revents & POLLIN)) continue;

        const int client = ::accept4(listener, nullptr, nullptr, SOCK_CLOEXEC);
        if (client < 0) continue;

        std::lock_guard<std::mutex> lock(mBridgeMutex);
        if (mStopPoll.load() || listener != mListenerFd) {
            ::close(client);
            return;
        }
        DropBridgeLocked();
        mBridgeFd = client;

        const std::array<std::uint8_t, 0> empty{};
        Frame frame;
        constexpr std::array<std::uint8_t, 4> expectedHello{'P', 'C', 'S', 'C'};
        bool cardReady = false;
        std::vector<std::uint8_t> cardAtr;
        if (!SendFrameLocked(Type::Hello, empty) || !ReceiveFrameLocked(frame, 2000) ||
            frame.type != Type::Hello ||
            !std::equal(frame.payload.begin(), frame.payload.end(), expectedHello.begin(), expectedHello.end()) ||
            !ReceiveFrameLocked(frame, 2000) || !DecodeReaderState(frame, cardReady, cardAtr)) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "Windows PC/SC bridge handshake failed");
            DropBridgeLocked();
            continue;
        }

        mCardReady = cardReady;
        std::size_t atrSize = 0;
        {
            std::lock_guard<std::mutex> stateLock(mStateMutex);
            mCardAtr = std::move(cardAtr);
            atrSize = mCardAtr.size();
        }
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "Windows PC/SC bridge connected; card %s ATR=%zu bytes",
                            mCardReady ? "present" : "absent", atrSize);
    }
}


void WsaNfc::StopBridge() {
    {
        std::lock_guard<std::mutex> lock(mBridgeMutex);
        if (mBridgeFd >= 0) {
            const std::array<std::uint8_t, 0> empty{};
            (void)SendFrameLocked(Type::Close, empty);
            DropBridgeLocked();
        }
        if (mListenerFd >= 0) {
            (void)::shutdown(mListenerFd, SHUT_RDWR);
            ::close(mListenerFd);
            mListenerFd = -1;
        }
    }
    if (mAcceptThread.joinable()) mAcceptThread.join();
}


bool WsaNfc::PollReaderStateLocked(bool& ready) {
    const std::array<std::uint8_t, 0> empty{};
    Frame frame;
    std::vector<std::uint8_t> atr;
    if (!SendFrameLocked(Type::ReaderState, empty) ||
        !ReceiveFrameLocked(frame, 2000) || !DecodeReaderState(frame, ready, atr)) {
        ready = false;
        DropBridgeLocked();
        return false;
    }
    {
        std::lock_guard<std::mutex> stateLock(mStateMutex);
        mCardAtr = std::move(atr);
    }
    return true;
}

bool WsaNfc::PollReaderState() {
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    bool ready = false;
    if (!PollReaderStateLocked(ready)) {
        const bool wasReady = mCardReady.exchange(false);
        if (wasReady) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "PCSC reader state: present -> unavailable (bridge poll failed)");
        }
        return false;
    }
    const bool previous = mCardReady.exchange(ready);
    if (previous != ready) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "PCSC reader state: %s",
                            ready ? "card present" : "card absent");
    }
    return ready;
}

bool WsaNfc::ExchangeApdu(std::span<const std::uint8_t> apdu, std::vector<std::uint8_t>& response) {
    if (apdu.size() < 4 || apdu.size() > WN::Nfc::Nci::kMaxReassembledApdu) return false;
    std::lock_guard<std::mutex> lock(mBridgeMutex);
    if (!SendFrameLocked(Type::ApduRequest, apdu)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "PC/SC APDU request could not be sent: command=%zu bytes",
                            apdu.size());
        DropBridgeLocked();
        return false;
    }

    Frame frame;
    if (!ReceiveFrameLocked(frame, 2000)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "PC/SC APDU response timed out or bridge disconnected");
        DropBridgeLocked();
        return false;
    }
    if (frame.type != Type::ApduResponse || frame.payload.size() < 4) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "Invalid PC/SC APDU response: frame_type=%u payload=%zu bytes",
                            static_cast<unsigned>(frame.type), frame.payload.size());
        DropBridgeLocked();
        return false;
    }
    const std::uint32_t pcscStatus = ReadU32(frame.payload);
    if (pcscStatus != 0) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "PC/SC APDU exchange failed: status=0x%08X response=%zu bytes",
                            pcscStatus, frame.payload.size() - 4);
        return false;
    }
    response.assign(frame.payload.begin() + 4, frame.payload.end());
    if (response.size() >= 2) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "PC/SC APDU exchange completed: command=%zu bytes response=%zu bytes SW=%02X%02X",
                            apdu.size(), response.size(),
                            static_cast<unsigned>(response[response.size() - 2]),
                            static_cast<unsigned>(response.back()));
    } else {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "PC/SC APDU exchange returned a short response: command=%zu bytes response=%zu bytes",
                            apdu.size(), response.size());
    }
    return !response.empty();
}

void WsaNfc::SendNci(std::vector<std::uint8_t> packet) {
    if (packet.empty()) return;
    LogNciPacket("TX", packet);
    std::shared_ptr<INfcClientCallback> callback;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        callback = mCallback;
    }
    if (!callback) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG, "sendData has no registered NFC callback");
        return;
    }
    const auto result = callback->sendData(packet);
    if (!result.isOk()) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "sendData callback failed: %s",
                            result.getDescription().c_str());
    } 
}

void WsaNfc::SendEvent(NfcEvent event, NfcStatus status) {
    const auto eventId = static_cast<int>(event);
    const auto statusId = static_cast<int>(status);
    const bool isCloseComplete = event == NfcEvent::CLOSE_CPLT;
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "sendEvent BEGIN event=%d status=%d", eventId, statusId);
    if (isCloseComplete) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "CLOSE_CPLT dispatch BEGIN status=%d", statusId);
    }

    std::shared_ptr<INfcClientCallback> callback;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        callback = mCallback;
    }
    if (!callback) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "sendEvent ABORT: no registered NFC callback");
        if (isCloseComplete) {
            __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                "CLOSE_CPLT dispatch ABORT: no registered callback");
        }
        return;
    }

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "sendEvent invoking Binder callback event=%d status=%d callback=%p",
                        eventId, statusId, callback.get());
    if (isCloseComplete) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "CLOSE_CPLT invoking Binder callback=%p", callback.get());
    }
    const auto started = std::chrono::steady_clock::now();
    const auto result = callback->sendEvent(event, status);
    const auto elapsed = std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now() - started).count();

    if (!result.isOk()) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "sendEvent Binder callback FAILED event=%d status=%d elapsed_ms=%lld: %s",
                            eventId, statusId, static_cast<long long>(elapsed),
                            result.getDescription().c_str());
        if (isCloseComplete) {
            __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                                "CLOSE_CPLT Binder callback FAILED status=%d elapsed_ms=%lld: %s",
                                statusId, static_cast<long long>(elapsed),
                                result.getDescription().c_str());
        }
    } else {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "sendEvent Binder callback RETURNED OK event=%d status=%d elapsed_ms=%lld",
                            eventId, statusId, static_cast<long long>(elapsed));
        if (isCloseComplete) {
            __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                                "CLOSE_CPLT Binder callback RETURNED OK status=%d elapsed_ms=%lld",
                                statusId, static_cast<long long>(elapsed));
        }
    }
}

void WsaNfc::SendDeactivation(std::uint8_t type, std::uint8_t reason) {
    mActivated = false;
    SendNci(WN::Nfc::Nci::DeactivationNotification(type, reason));
}

void WsaNfc::PollLoop() {
    while (!mStopPoll.load()) {
        if (mDiscoveryActive.load() && mTypeAPollEnabled.load()) {
            const bool ready = PollReaderState();
            const bool announced = mTargetAnnounced.load();
            if (ready && mDiscoveryActive.load() && !announced && !mTargetSleeping.load()) {
                if (!mTargetAnnounced.exchange(true)) {
                    // NFA's first DISCOVER_NTF enters W4_ALL_DISCOVERIES; the final
                    // notification moves it to W4_HOST_SELECT. Android's JNI layer also
                    // counts non-NFC-DEP notifications as selectable protocols, then
                    // decrements once on LAST. Use ISO-DEP/MORE followed by NFC-DEP/LAST:
                    // the count remains zero, while selectFirstTag() skips the NFC-DEP
                    // entry and selects the real ISO-DEP target.
                    SendNci(WN::Nfc::Nci::TypeADiscoveryNotification(
                        WN::Nfc::Nci::kDiscoverNtfMore));
                    SendNci(WN::Nfc::Nci::TypeANfcDepSentinelNotification(
                        WN::Nfc::Nci::kDiscoverNtfLast));
                }
            } else if (!ready) {
                if (announced && mTargetAnnounced.exchange(false) && mActivated.exchange(false)) {
                    // Link loss from an activated target returns the NFCC to Idle;
                    // the host will explicitly start RF_DISCOVER again.
                    mDiscoveryActive = false;
                    SendDeactivation(0x00, 0x02);
                }
                // A sleeping or merely discovered target becomes eligible again
                // after removal. No deactivation NTF is sent for an unselected target.
                mTargetSleeping = false;
            }
        }
        std::this_thread::sleep_for(std::chrono::milliseconds(350));
    }
}

void WsaNfc::NciLoop() {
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

bool WsaNfc::StopSession(bool notifyClient) {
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
    mTypeAPollEnabled = false;
    mTargetAnnounced = false;
    mTargetSleeping = false;
    mActivated = false;

    // Close/shutdown the transport before joining workers. Bounded receives let
    // an in-flight bridge read unwind instead of making close() wait forever.
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: stopping PC/SC bridge");
    StopBridge();
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: PC/SC bridge stopped");

    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: waiting for poll thread");
    if (mPollThread.joinable()) mPollThread.join();
    if (mNciThread.joinable()) mNciThread.join();
    if (mApduThread.joinable()) mApduThread.join();
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup: poll, NCI and APDU workers stopped");

    if (notifyClient) {
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "session cleanup: dispatching CLOSE_CPLT to existing callback");
        SendEvent(NfcEvent::CLOSE_CPLT, NfcStatus::OK);
        __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                            "session cleanup: CLOSE_CPLT dispatch returned");
    } else {
        // This is stale-session recovery from inside open(). Never call back
        // synchronously here: JNI may be holding the same callback mutex.
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "session cleanup: stale session reset without CLOSE_CPLT callback");
    }

    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        mCallback.reset();
        mPendingData.Reset();
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "session cleanup complete; notifyClient=%d", notifyClient ? 1 : 0);
    return true;
}

ndk::ScopedAStatus WsaNfc::open(const std::shared_ptr<INfcClientCallback>& clientCallback) {
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "AIDL open() called; callback=%s",
                        clientCallback ? "present" : "null");
    if (!clientCallback) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "open() rejected: null callback");
        return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int>(NfcStatus::FAILED));
    }

    bool alreadyOpened = false;
    std::shared_ptr<INfcClientCallback> previousCallback;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        alreadyOpened = mOpened;
        if (alreadyOpened) {
            previousCallback = mCallback;
            // A framework retry can arrive after the previous NFC process died
            // while the HAL service remained alive. Rebind the live session to
            // the new callback instead of rejecting open() and stranding JNI.
            mCallback = clientCallback;
            mPendingData.Reset();
        } else {
            mCallback = clientCallback;
        }
    }

    if (alreadyOpened) {
        mDiscoveryActive = false;
        mTypeAPollEnabled = false;
        mTargetAnnounced = false;
        mTargetSleeping = false;
        mActivated = false;
        {
            std::lock_guard<std::mutex> lock(mNciQueueMutex);
            mNciQueue.clear();
        }
        {
            std::lock_guard<std::mutex> lock(mApduQueueMutex);
            mApduQueue.clear();
        }
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "open() retry on active virtual NFCC; preserving PC/SC bridge and rebinding callback");
        if (!SendEventAsync(clientCallback, NfcEvent::OPEN_CPLT, NfcStatus::OK)) {
            std::lock_guard<std::mutex> lock(mStateMutex);
            if (mCallback == clientCallback) mCallback = previousCallback;
            return ndk::ScopedAStatus::fromServiceSpecificError(
                static_cast<int>(NfcStatus::ERR_TRANSPORT));
        }
        return ndk::ScopedAStatus::ok();
    }

    mStopPoll = false;
    mStopNci = false;
    mStopApdu = false;
    if (!StartBridge()) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "open() failed: StartBridge() failed");
        std::lock_guard<std::mutex> lock(mStateMutex);
        mCallback.reset();
        return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int>(NfcStatus::ERR_TRANSPORT));
    }

    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        mOpened = true;
        mPendingData.Reset();
    }
    mDiscoveryActive = false;
    mTypeAPollEnabled = false;
    mTargetAnnounced = false;
    mTargetSleeping = false;
    mActivated = false;
    mPollThread = std::thread(&WsaNfc::PollLoop, this);
    mNciThread = std::thread(&WsaNfc::NciLoop, this);
    mApduThread = std::thread(&WsaNfc::ApduLoop, this);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "open() initialized; queueing asynchronous OPEN_CPLT");
    if (!SendEventAsync(clientCallback, NfcEvent::OPEN_CPLT, NfcStatus::OK)) {
        // Do not fall back to a synchronous callback: that would recreate the
        // JNI DownloadFirmware() lock inversion. Roll back the partially opened HAL.
        mStopPoll = true;
        mStopNci = true;
        mNciQueueCondition.notify_all();
        mStopApdu = true;
        mApduQueueCondition.notify_all();
        StopBridge();
        if (mPollThread.joinable()) mPollThread.join();
        if (mNciThread.joinable()) mNciThread.join();
        if (mApduThread.joinable()) mApduThread.join();
        {
            std::lock_guard<std::mutex> lock(mStateMutex);
            mOpened = false;
            mCallback.reset();
            mPendingData.Reset();
        }
        return ndk::ScopedAStatus::fromServiceSpecificError(
            static_cast<int>(NfcStatus::ERR_TRANSPORT));
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "open() returning AIDL success; OPEN_CPLT callback is asynchronous");
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::close(NfcCloseType type) {
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "AIDL close() BEGIN type=%d", static_cast<int>(type));
    if (!StopSession(true)) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG,
                            "AIDL close() rejected: HAL is not open");
        return ndk::ScopedAStatus::fromServiceSpecificError(
            static_cast<int>(NfcStatus::FAILED));
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "AIDL close() returning success type=%d", static_cast<int>(type));
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::coreInitialized() {
    // Serialize POST_INIT_CPLT against close(). Android calls coreInitialized()
    // in both the one-shot firmware check and normal NFC startup. The framework
    // closes the HAL after the firmware check; normal NFC startup keeps it open.
    // Do not self-close here: that would also tear down a real NFC enable session.
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG, "AIDL coreInitialized() BEGIN");
    if (!IsOpened()) {
        __android_log_print(ANDROID_LOG_ERROR, LOG_TAG, "coreInitialized() rejected: HAL is not open");
        return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int>(NfcStatus::FAILED));
    }
    SendEvent(NfcEvent::POST_INIT_CPLT, NfcStatus::OK);
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "AIDL coreInitialized() completed; framework owns any subsequent close()");
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::factoryReset() {
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::getConfig(NfcConfig* config) {
    if (!config) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    *config = NfcConfig{};

    // WSA emulates only an NFC-A passive-poll ISO-DEP target. These NXP/vendor
    // protocol and discovery extensions are not implemented by this virtual NFCC.
    // AIDL requires 0xFF, not zero, for every unsupported proprietary field.
    constexpr std::uint8_t kUnsupported = 0xFF;
    config->nfaProprietaryCfg.protocol18092Active = kUnsupported;
    config->nfaProprietaryCfg.protocolBPrime = kUnsupported;
    config->nfaProprietaryCfg.protocolDual = kUnsupported;
    config->nfaProprietaryCfg.protocol15693 = kUnsupported;
    config->nfaProprietaryCfg.protocolKovio = kUnsupported;
    config->nfaProprietaryCfg.protocolMifare = kUnsupported;
    config->nfaProprietaryCfg.discoveryPollKovio = kUnsupported;
    config->nfaProprietaryCfg.discoveryPollBPrime = kUnsupported;
    config->nfaProprietaryCfg.discoveryListenBPrime = kUnsupported;

    config->nfaPollBailOutMode = true;  // PA_BAIL_OUT defaults to enabled (NCI 1.0).
    config->maxIsoDepTransceiveLength = 65535;
    config->presenceCheckAlgorithm = PresenceCheckAlgorithm::I_BLOCK;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::powerCycle() {
    std::lock_guard<std::mutex> lifecycleLock(mLifecycleMutex);
    std::shared_ptr<INfcClientCallback> callback;
    {
        std::lock_guard<std::mutex> lock(mStateMutex);
        if (!mOpened || !mCallback) {
            return ndk::ScopedAStatus::fromServiceSpecificError(
                static_cast<int>(NfcStatus::FAILED));
        }
        callback = mCallback;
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

    // A virtual power cycle resets NFCC protocol state, not the Windows PC/SC
    // transport. The framework will issue CORE_RESET/CORE_INIT again.
    mDiscoveryActive = false;
    mTypeAPollEnabled = false;
    mTargetAnnounced = false;
    mTargetSleeping = false;
    mActivated = false;
    if (!SendEventAsync(callback, NfcEvent::OPEN_CPLT, NfcStatus::OK)) {
        return ndk::ScopedAStatus::fromServiceSpecificError(
            static_cast<int>(NfcStatus::ERR_TRANSPORT));
    }
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::preDiscover() {
    if (!IsOpened()) {
        return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int>(NfcStatus::FAILED));
    }

    // No vendor-specific RF setup is required. A successful AIDL return tells
    // libnfc-nci to wait for PRE_DISCOVER_CPLT; an error means proceed directly
    // with RF_DISCOVER. Do not manufacture an asynchronous completion event.
    __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                        "preDiscover(): no vendor setup required; continuing immediately");
    return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int>(NfcStatus::FAILED));
}

ndk::ScopedAStatus WsaNfc::setEnableVerboseLogging(bool enable) {
    mVerbose = enable;
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::isVerboseLoggingEnabled(bool* enabled) {
    if (!enabled) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    *enabled = mVerbose.load();
    return ndk::ScopedAStatus::ok();
}

ndk::ScopedAStatus WsaNfc::controlGranted(NfcStatus* status) {
    if (!status) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    if (!IsOpened()) return ndk::ScopedAStatus::fromServiceSpecificError(static_cast<int>(NfcStatus::FAILED));
    *status = NfcStatus::OK;
    return ndk::ScopedAStatus::ok();
}

void WsaNfc::HandleCommand(const PacketView& packet) {
    using namespace WN::Nfc::Nci;
    if (packet.groupOrConnection == kCoreGroup) {
        switch (packet.opcode) {
        case kCoreReset: {
            if (packet.payload.size() != 1 || packet.payload[0] > 0x01) {
                SendNci(StatusResponse(kCoreGroup, packet.opcode, 0x02));
                return;
            }
            const bool resetConfig = packet.payload[0] == 0x01;
            mDiscoveryActive = false;
            mTypeAPollEnabled = false;
            mTargetAnnounced = false;
            mTargetSleeping = false;
            mActivated = false;
            if (resetConfig) {
                mConfigParameters = {
                    {0x00, {0xE8, 0x03}},  // TOTAL_DURATION: 1000 ms
                    {0x01, {0x01}},       // CON_DEVICE_LIMIT: one synthetic target (read-only)
                    {0x08, {0x00}},       // PA_BAIL_OUT: NCI 1.0 default
                };
            }
            {
                std::lock_guard<std::mutex> lock(mStateMutex);
                mPendingData.Reset();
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
            std::vector<std::uint8_t> invalidParameters;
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
                const std::uint8_t id = packet.payload[offset++];
                const std::size_t length = packet.payload[offset++];
                if (length > 0xFB || offset + length > packet.payload.size()) {
                    SendNci(StatusResponse(kCoreGroup, kCoreSetConfig, 0x02));
                    return;
                }

                const auto found = mConfigParameters.find(id);
                if (found == mConfigParameters.end() || id == 0x01 ||
                    length != found->second.size()) {
                    invalidParameters.push_back(id);
                } else {
                    found->second.assign(packet.payload.begin() + static_cast<std::ptrdiff_t>(offset),
                                         packet.payload.begin() + static_cast<std::ptrdiff_t>(offset + length));
                }
                offset += length;
            }
            if (offset != packet.payload.size()) {
                SendNci(StatusResponse(kCoreGroup, kCoreSetConfig, 0x02));
                return;
            }

            std::vector<std::uint8_t> response{
                invalidParameters.empty() ? static_cast<std::uint8_t>(0x00) :
                                            static_cast<std::uint8_t>(0x09),
                static_cast<std::uint8_t>(invalidParameters.size())};
            response.insert(response.end(), invalidParameters.begin(), invalidParameters.end());
            SendNci(Control(kMessageResponse, kCoreGroup, kCoreSetConfig, response));
            return;
        }
        case kCoreConnCreate: {
            // This virtual NFCC exposes only the static RF connection (ID 0).
            // Dynamic NFCEE/loopback connections are not implemented.
            const std::array<std::uint8_t, 4> response{0x01, 0x00, 0xFF, 0x00};
            SendNci(Control(kMessageResponse, kCoreGroup, kCoreConnCreate, response));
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
            for (std::size_t i = 1; i < packet.payload.size(); ++i) {
                const std::uint8_t id = packet.payload[i];
                const auto found = mConfigParameters.find(id);
                if (found == mConfigParameters.end()) {
                    invalidParameters.push_back(id);
                } else {
                    validParameters.push_back(id);
                    validParameters.push_back(static_cast<std::uint8_t>(found->second.size()));
                    validParameters.insert(validParameters.end(), found->second.begin(), found->second.end());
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

    if (packet.groupOrConnection == kRfGroup) {
        switch (packet.opcode) {
        case kRfDiscoverMap: {
            // RF_DISCOVER_MAP_CMD configures the default interface for a protocol/mode.
            // The DH can explicitly override that mapping for an individual target with
            // RF_DISCOVER_SELECT_CMD, which is how Android selects ISO-DEP here. Keep
            // accepting a well-formed mapping table, but do not use it to hide this target.
            if (mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06)); // semantic error
                return;
            }
            if (packet.payload.empty()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            const std::size_t count = packet.payload[0];
            if (packet.payload.size() != 1 + count * 3) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            return;
        }
        case kRfT3tPolling: {
            // The virtual controller does not implement NFC-F/T3T. Accept the
            // polling configuration as an empty capability so NFC-A discovery
            // can proceed without inventing a Type-F target.
            if (packet.payload.size() != 4) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            return;
        }
        case kRfSetListenModeRouting: {
            // WSA has no listen-mode RF interface or routing table. Accept a
            // syntactically valid table update as a no-op so host routing setup
            // cannot stall reader-mode discovery.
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
            for (std::size_t i = 0; i < count; ++i) {
                if (offset + 2 > packet.payload.size()) {
                    SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                    return;
                }
                ++offset;  // routing entry type
                const std::size_t length = packet.payload[offset++];
                if (offset + length > packet.payload.size()) {
                    SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                    return;
                }
                offset += length;
            }
            if (offset != packet.payload.size()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            return;
        }
        case kRfGetListenModeRouting: {
            if (!packet.payload.empty()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            // NCI 1.0 uses a separate notification after the response.
            const std::array<std::uint8_t, 2> emptyRouting{0x00, 0x00};
            SendNci(Control(kMessageNotification, kRfGroup, packet.opcode, emptyRouting));
            return;
        }
        case kRfDiscover: {
            // RF_DISCOVER_CMD: count followed by (technology/mode, frequency)
            // pairs. We emulate NFC-A passive poll only; PC/SC work is performed
            // by PollLoop, never on this synchronous Binder write() call.
            if (packet.payload.empty()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            const std::size_t count = packet.payload[0];
            if (packet.payload.size() != 1 + count * 2) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            bool typeAPollRequested = false;
            for (std::size_t i = 0, offset = 1; i < count; ++i, offset += 2) {
                if (packet.payload[offset] == kRfTechModePollA &&
                    packet.payload[offset + 1] != 0x00) {
                    typeAPollRequested = true;
                }
            }
            if (mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0xA0)); // already started
                return;
            }

            // Poll the synthetic target whenever Android requests NFC-A passive poll.
            // RF_DISCOVER_SELECT_CMD will explicitly select the ISO-DEP RF interface.
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            mTargetAnnounced = false;
            mTargetSleeping = false;
            mTypeAPollEnabled = typeAPollRequested;
            mDiscoveryActive = true;
            return;
        }
        case kRfDiscoverSelect: {
            if (!mDiscoveryActive.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06)); // semantic error
                return;
            }
            if (!mTargetAnnounced.load() || !mCardReady.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0xA1)); // activation failed
                return;
            }
            if (packet.payload.size() != 3) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            if (!IsIsoDepPollSelection(packet.payload) || !mTypeAPollEnabled.load()) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x01));
                return;
            }
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            std::vector<std::uint8_t> atr;
            {
                std::lock_guard<std::mutex> stateLock(mStateMutex);
                atr = mCardAtr;
            }
            std::vector<std::uint8_t> historicalBytes;
            const bool atrParsed = ExtractAtrHistoricalBytes(atr, historicalBytes);
            __android_log_print(atrParsed ? ANDROID_LOG_INFO : ANDROID_LOG_WARN, LOG_TAG,
                                "PC/SC ATR at RF selection: parsed=%u ATR=%zu bytes [%s] historical=%zu bytes [%s]",
                                atrParsed ? 1u : 0u, atr.size(), FormatBytes(atr).c_str(),
                                historicalBytes.size(), FormatBytes(historicalBytes).c_str());
            if (!atrParsed) {
                // Keep activation possible for diagnostics, but make loss of ATR
                // metadata explicit instead of silently hiding a bad/missing ATR.
                historicalBytes.clear();
            }
            mActivated = true;
            SendNci(TypeAActivatedNotification(historicalBytes));
            return;
        }
        case kRfDeactivate: {
            if (packet.payload.size() != 1) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x02));
                return;
            }
            const std::uint8_t type = packet.payload[0];
            if (type > 0x03) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x09));
                return;
            }
            if (!mDiscoveryActive.load() || (!mActivated.load() && type != 0x00)) {
                SendNci(StatusResponse(kRfGroup, packet.opcode, 0x06)); // semantic error
                return;
            }

            const bool wasActivated = mActivated.exchange(false);
            SendNci(StatusResponse(kRfGroup, packet.opcode));
            mTargetAnnounced = false;
            if (type == 0x00) {
                mDiscoveryActive = false;  // Idle, valid from Discovery/WaitForHostSelect too
                mTargetSleeping = false;
            } else if (type == 0x01 || type == 0x02) {
                // NCI 1.0 Sleep and Sleep_AF: suppress this target until removal.
                mDiscoveryActive = true;
                mTargetSleeping = true;
            } else {
                // NCI 1.0 Discovery is type 3 (Sleep_AF is type 2).
                mDiscoveryActive = true;
                mTargetSleeping = true;
            }
            if (wasActivated) SendDeactivation(type, 0x00);
            if (type == 0x03) mTargetSleeping = false;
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

void WsaNfc::HandleData(const PacketView& packet) {
    using namespace WN::Nfc::Nci;
    if (!mActivated.load() || packet.groupOrConnection != 0) {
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
    // this packet has been received and the receive buffer is reusable, even if
    // the payload later fails APDU-chain validation.
    SendNci(ConnectionCreditsNotification(packet.groupOrConnection, 1));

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
        return;
    }

    if (result == WN::Nfc::Nci::ReassemblyResult::Incomplete) {
        __android_log_print(ANDROID_LOG_DEBUG, LOG_TAG,
                            "NCI DATA chain incomplete; awaiting next fragment");
        return;
    }
    __android_log_print(ANDROID_LOG_INFO, LOG_TAG,
                        "NCI DATA APDU reassembled: bytes=%zu", apdu.size());

    bool queued = false;
    {
        std::lock_guard<std::mutex> lock(mApduQueueMutex);
        constexpr std::size_t kMaxQueuedApdus = 32;
        if (!mStopApdu.load() && mApduQueue.size() < kMaxQueuedApdus) {
            mApduQueue.emplace_back(std::move(apdu));
            queued = true;
        }
    }
    if (queued) {
        mApduQueueCondition.notify_one();
    } else {
        const std::vector<std::uint8_t> failure{0x6F, 0x00};
        for (auto& fragment : WN::Nfc::Nci::FragmentData(failure, packet.groupOrConnection)) {
            SendNci(std::move(fragment));
        }
    }
}

void WsaNfc::ApduLoop() {
    while (true) {
        std::vector<std::uint8_t> apdu;
        {
            std::unique_lock<std::mutex> lock(mApduQueueMutex);
            mApduQueueCondition.wait(lock, [this] {
                return mStopApdu.load() || !mApduQueue.empty();
            });
            if (mStopApdu.load()) return;
            apdu = std::move(mApduQueue.front());
            mApduQueue.pop_front();
        }

        std::vector<std::uint8_t> response;
        if (!ExchangeApdu(apdu, response)) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "APDU worker returning 6F00: command=%zu bytes",
                                apdu.size());
            response = {0x6F, 0x00};
        }
        if (mStopApdu.load() || !mActivated.load()) continue;

        for (auto& fragment : WN::Nfc::Nci::FragmentData(response, 0)) {
            SendNci(std::move(fragment));
        }
    }
}

ndk::ScopedAStatus WsaNfc::write(const std::vector<std::uint8_t>& data, std::int32_t* written) {
    // Log at the Binder/AIDL entry point, before validation or any early return.
    // This distinguishes a command not delivered to the HAL from one rejected here.
    __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                        "WRITE-ENTRY size=%zu written=%p nci=%02X %02X %02X",
                        data.size(), static_cast<void*>(written),
                        data.size() > 0 ? data[0] : 0,
                        data.size() > 1 ? data[1] : 0,
                        data.size() > 2 ? data[2] : 0);
    if (!written) return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    *written = 0;
    if (!IsOpened() || mStopNci.load()) {
        return ndk::ScopedAStatus::fromServiceSpecificError(
            static_cast<int>(NfcStatus::FAILED));
    }

    PacketView packet;
    if (!WN::Nfc::Nci::Parse(data, packet)) {
        __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                            "write() rejected malformed NCI packet (%zu bytes)", data.size());
        return ndk::ScopedAStatus::fromExceptionCode(EX_ILLEGAL_ARGUMENT);
    }

    LogNciPacket("RX", data);
    {
        std::lock_guard<std::mutex> lock(mNciQueueMutex);
        constexpr std::size_t kMaxQueuedNciPackets = 64;
        if (mStopNci.load() || mNciQueue.size() >= kMaxQueuedNciPackets) {
            __android_log_print(ANDROID_LOG_WARN, LOG_TAG,
                                "write() NCI queue unavailable/full; queued=%zu",
                                mNciQueue.size());
            return ndk::ScopedAStatus::fromServiceSpecificError(
                static_cast<int>(NfcStatus::ERR_TRANSPORT));
        }
        mNciQueue.emplace_back(data);
    }
    mNciQueueCondition.notify_one();

    // AIDL write() acknowledges that the packet was accepted in order. The
    // NCI worker sends responses/notifications independently, like a controller
    // transport read thread; PC/SC latency never blocks this Binder transaction.
    *written = static_cast<std::int32_t>(data.size());
    return ndk::ScopedAStatus::ok();
}

}  // namespace aidl::android::hardware::nfc::wsa
