// WSA-Next © 2026 Marek Wesołowski
// Android AIDL NFC HAL backed by the Windows PC/SC bridge.
#pragma once

#include <aidl/android/hardware/nfc/BnNfc.h>

#include "Nci.h"
#include "Wire.h"

#include <atomic>
#include <cstdint>
#include <condition_variable>
#include <deque>
#include <memory>
#include <span>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <vector>

namespace aidl::android::hardware::nfc::wsa {

class WsaNfc final : public BnNfc {
public:
    WsaNfc() = default;
    ~WsaNfc() override;

    ndk::ScopedAStatus open(const std::shared_ptr<INfcClientCallback>& clientCallback) override;
    ndk::ScopedAStatus close(NfcCloseType type) override;
    ndk::ScopedAStatus coreInitialized() override;
    ndk::ScopedAStatus factoryReset() override;
    ndk::ScopedAStatus getConfig(NfcConfig* config) override;
    ndk::ScopedAStatus powerCycle() override;
    ndk::ScopedAStatus preDiscover() override;
    ndk::ScopedAStatus write(const std::vector<std::uint8_t>& data, std::int32_t* written) override;
    ndk::ScopedAStatus setEnableVerboseLogging(bool enable) override;
    ndk::ScopedAStatus isVerboseLoggingEnabled(bool* enabled) override;
    ndk::ScopedAStatus controlGranted(NfcStatus* status) override;

private:
    bool IsOpened();
    bool StopSession(bool notifyClient);
    bool StartBridge();
    void StopBridge();
    void AcceptLoop();
    void DropBridgeLocked();
    bool SendFrameLocked(WN::Nfc::Wire::Type type, std::span<const std::uint8_t> payload);
    bool ReceiveFrameLocked(WN::Nfc::Wire::Frame& frame, int timeoutMs = 2000);
    bool PollReaderStateLocked(bool& ready);
    bool PollReaderState();
    bool ExchangeApdu(std::span<const std::uint8_t> apdu, std::vector<std::uint8_t>& response);
    void PollLoop();
    void NciLoop();
    void ApduLoop();
    void SendNci(std::vector<std::uint8_t> packet);
    void SendEvent(NfcEvent event, NfcStatus status);
    void HandleCommand(const WN::Nfc::Nci::PacketView& packet);
    void HandleData(const WN::Nfc::Nci::PacketView& packet);
    void SendDeactivation(std::uint8_t type, std::uint8_t reason);

    // Serialize open/close and stale-session recovery across Binder threads.
    std::mutex mLifecycleMutex;
    std::mutex mStateMutex;
    std::mutex mBridgeMutex;
    std::mutex mNciQueueMutex;
    std::condition_variable mNciQueueCondition;
    std::deque<std::vector<std::uint8_t>> mNciQueue;
    std::mutex mApduQueueMutex;
    std::condition_variable mApduQueueCondition;
    std::deque<std::vector<std::uint8_t>> mApduQueue;
    std::shared_ptr<INfcClientCallback> mCallback;
    std::vector<std::uint8_t> mCardAtr;  // Protected by mStateMutex; supplied by PC/SC ReaderState.
    WN::Nfc::Nci::DataReassembler mPendingData;
    int mBridgeFd = -1;
    int mListenerFd = -1;
    bool mOpened = false;
    std::atomic_bool mStopPoll{false};
    std::atomic_bool mStopNci{false};
    std::atomic_bool mStopApdu{false};
    std::atomic_bool mVerbose{false};
    std::atomic_bool mCardReady{false};
    std::atomic_bool mDiscoveryActive{false};
    std::atomic_bool mTypeAPollEnabled{false};
    std::atomic_bool mTargetAnnounced{false};
    std::atomic_bool mTargetSleeping{false};
    std::unordered_map<std::uint8_t, std::vector<std::uint8_t>> mConfigParameters{
        {0x00, {0xE8, 0x03}},  // TOTAL_DURATION: 1000 ms
        {0x01, {0x01}},       // CON_DEVICE_LIMIT: one synthetic target (read-only)
        {0x08, {0x00}},       // PA_BAIL_OUT: NCI 1.0 default
    };
    std::atomic_bool mActivated{false};
    std::thread mPollThread;
    std::thread mNciThread;
    std::thread mApduThread;
    std::thread mAcceptThread;
};

}  // namespace aidl::android::hardware::nfc::wsa
