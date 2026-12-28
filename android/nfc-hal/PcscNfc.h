// WSA-Next © 2026 Marek Wesołowski
// Android HIDL 1.2 NFC HAL backed by the native PN532 reader bridge.
#pragma once

#include <android/hardware/nfc/1.2/INfc.h>

#include "Nci.h"
#include "Wire.h"

#include <array>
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
#include <utility>

namespace android::hardware::nfc::V1_2::implementation {

using android::hardware::nfc::V1_0::INfcClientCallback;
using android::hardware::nfc::V1_0::NfcStatus;
using INfcClientCallback11 = android::hardware::nfc::V1_1::INfcClientCallback;
using android::hardware::nfc::V1_1::NfcEvent;
using android::hardware::nfc::V1_1::NfcConfig;
using android::hardware::nfc::V1_1::PresenceCheckAlgorithm;

class PcscNfc final : public android::hardware::nfc::V1_2::INfc,
                     public android::hardware::hidl_death_recipient {
public:
    PcscNfc() = default;
    ~PcscNfc() override;

    android::hardware::Return<NfcStatus> open(
        const android::sp<INfcClientCallback>& clientCallback) override;
    android::hardware::Return<NfcStatus> open_1_1(
        const android::sp<INfcClientCallback11>& clientCallback) override;
    android::hardware::Return<NfcStatus> close() override;
    android::hardware::Return<NfcStatus> closeForPowerOffCase() override;
    android::hardware::Return<NfcStatus> coreInitialized(
        const android::hardware::hidl_vec<std::uint8_t>& data) override;
    android::hardware::Return<void> factoryReset() override;
    android::hardware::Return<void> getConfig(getConfig_cb callback) override;
    android::hardware::Return<void> getConfig_1_2(getConfig_1_2_cb callback) override;
    android::hardware::Return<NfcStatus> powerCycle() override;
    android::hardware::Return<NfcStatus> prediscover() override;
    android::hardware::Return<std::uint32_t> write(
        const android::hardware::hidl_vec<std::uint8_t>& data) override;
    android::hardware::Return<NfcStatus> controlGranted() override;

    // Tear down the session if the framework-side callback process dies.
    void serviceDied(uint64_t cookie,
                     const android::wp<android::hidl::base::V1_0::IBase>& who) override;

private:
    struct ApduWorkItem {
        std::vector<std::uint8_t> command;
        std::uint64_t activationEpoch = 0;
        bool frameInterface = false;
        bool nfcDepInterface = false;
        bool t3tPolling = false;
    };

    // Invalidate queued/in-flight APDUs whenever an RF activation ends or is replaced.
    void InvalidateApduSession();

    // The HIDL 1.0 and 1.1 open entry points share one lifecycle implementation.
    // Keeping the 1.1 callback separately lets us use sendEvent_1_1 when available.
    NfcStatus OpenSession(const android::sp<INfcClientCallback>& callback,
                          const android::sp<INfcClientCallback11>& callback11);
    bool IsOpened();
    bool StopSession(bool notifyClient);
    bool StartBridge();
    void StopBridge();
    void DropBridgeLocked();
    bool SendFrameLocked(WN::Nfc::Wire::Type type, std::span<const std::uint8_t> payload);
    bool ReceiveFrameLocked(WN::Nfc::Wire::Frame& frame, int timeoutMs = 2000);
    bool PollReaderStateLocked(bool& ready, bool pollInventory);
    bool PollReaderState(bool& ready, bool pollInventory);
    bool ExchangeApdu(std::span<const std::uint8_t> apdu, std::vector<std::uint8_t>& response);
    bool ExchangeFrame(std::span<const std::uint8_t> frame, std::vector<std::uint8_t>& response);
    bool ActivateNfcDep(const WN::Nfc::Nci::NativeTarget& target,
                        std::span<const std::uint8_t> generalBytes,
                        std::vector<std::uint8_t>& atrResponse);
    bool ExchangeNfcDep(std::span<const std::uint8_t> data,
                        std::vector<std::uint8_t>& response);
    bool ControlTarget(std::uint8_t targetNumber, std::uint8_t operation);
    void PollLoop();
    void NciLoop();
    void ApduLoop();
    void SendNci(std::vector<std::uint8_t> packet);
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
    std::deque<ApduWorkItem> mApduQueue;
    android::sp<INfcClientCallback> mCallback;
    android::sp<INfcClientCallback11> mCallback11;
    // Incremented whenever the active framework callback changes. The cookie
    // prevents a delayed death notification for an old callback killing a new session.
    std::uint64_t mCallbackGeneration = 0;  // Protected by mStateMutex.
    std::vector<std::uint8_t> mCardAtr;  // Optional reader metadata; never treated as NFC ATS.
    std::vector<WN::Nfc::Nci::NativeTarget> mTargets;  // Exact PN532 inventory, up to two Tg entries.
    std::vector<WN::Nfc::Nci::NativeTarget> mAdvertisedTargets;
    std::vector<WN::Nfc::Nci::RfProtocolMapping> mRfProtocolMappings;
    // NCI listen-routing TLVs; this virtual NFCC accepts DH routes only.
    std::vector<std::uint8_t> mListenRoutingTable;
    std::vector<std::uint8_t> mPendingListenRoutingTable;
    bool mRfProtocolMappingValid = true;
    std::uint16_t mEffectiveTotalDurationMs = 1000;
    std::vector<std::pair<std::uint8_t, std::uint8_t>> mPn532PollProfile; // PN532 type, NCI discovery frequency.  // RF_DISCOVER_MAP_CMD state.  // ISO-DEP endpoints in current NCI batch.
    WN::Nfc::Nci::DataReassembler mPendingData;
    int mBridgeFd = -1;
    bool mOpened = false;
    std::atomic_bool mStopPoll{false};
    std::atomic_bool mStopNci{false};
    std::atomic_bool mStopApdu{false};
    std::atomic_bool mCardReady{false};
    std::atomic_bool mDiscoveryActive{false};
    std::atomic_bool mPollingEnabled{false};
    std::atomic_bool mTargetAnnounced{false};
    std::atomic<std::uint8_t> mTargetSleepingMask{0};
    std::atomic<std::uint8_t> mActivatedTargetId{0};
    std::atomic<std::uint8_t> mActivePn532TargetNumber{0};
    std::atomic<std::uint8_t> mActiveRfInterface{0};
    std::atomic<std::uint8_t> mActiveProtocol{0};
    std::atomic<std::uint8_t> mActiveRfTechMode{0};
    std::atomic<std::uint8_t> mActiveTxBitRate{0};
    std::atomic<std::uint8_t> mActiveRxBitRate{0};
    std::unordered_map<std::uint8_t, std::vector<std::uint8_t>> mConfigParameters{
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
    std::atomic_bool mActivated{false};
    std::atomic<std::uint64_t> mActivationEpoch{0};
    // Invalidates PollLoop snapshots captured before an explicit RF target release.
    std::atomic<std::uint64_t> mInventoryGeneration{0};
    std::thread mPollThread;
    std::thread mNciThread;
    std::thread mApduThread;
};

}  // namespace android::hardware::nfc::V1_2::implementation
