// WSA-Next © 2026 Marek Wesołowski - wesmar
// Portable NFC wire-protocol and NCI packet tests. No reader, card, Android image or network is required.
#include "Protocol.h"
#include "Nci.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <span>
#include <vector>

using namespace WN::Nfc::Wire;

namespace {
int failures = 0;

#define CHECK(condition) do { if (!(condition)) { \
    std::cerr << __FILE__ << ':' << __LINE__ << ": CHECK failed: " #condition "\n"; ++failures; \
} } while (false)

void ActivationFailureReopensDiscoveryGate() {
    std::atomic_bool announced{true};
    CHECK(WN::Nfc::Nci::ResetAnnouncementAfterActivationFailure(announced));
    CHECK(!announced.load());
    // Releasing an already-open gate is harmless and must not claim a transition.
    CHECK(!WN::Nfc::Nci::ResetAnnouncementAfterActivationFailure(announced));
    CHECK(!announced.load());
}

void EmptyFrame() {
    const auto bytes = Encode(Type::Hello, {});
    CHECK(bytes.size() == kHeaderSize);
    Decoder decoder;
    CHECK(decoder.Feed(bytes));
    const auto frame = decoder.Next();
    CHECK(frame.has_value());
    if (frame) {
        CHECK(frame->type == Type::Hello);
        CHECK(frame->payload.empty());
    }
    CHECK(!decoder.Next().has_value());
    CHECK(!decoder.failed());
}

void FrameInterfaceWireTypes() {
    const std::vector<std::uint8_t> rawCommand{0x30, 0x04, 0x05};
    const auto requestBytes = Encode(Type::FrameRequest, rawCommand);
    CHECK(IsKnownType(static_cast<std::uint8_t>(Type::FrameRequest)));
    Decoder requestDecoder;
    CHECK(requestDecoder.Feed(requestBytes));
    const auto request = requestDecoder.Next();
    CHECK(request && request->type == Type::FrameRequest);
    if (request) CHECK(request->payload == rawCommand);

    const std::vector<std::uint8_t> rawResponse{0x00, 0x11, 0x22, 0x33};
    const auto responseBytes = Encode(Type::FrameResponse, rawResponse);
    CHECK(IsKnownType(static_cast<std::uint8_t>(Type::FrameResponse)));
    Decoder responseDecoder;
    CHECK(responseDecoder.Feed(responseBytes));
    const auto response = responseDecoder.Next();
    CHECK(response && response->type == Type::FrameResponse);
    if (response) CHECK(response->payload == rawResponse);
}

void FragmentedHeaderAndPayload() {
    const std::vector<std::uint8_t> payload{0x00, 0xA4, 0x00, 0x00, 0x02, 0x3F, 0x00};
    const auto bytes = Encode(Type::ApduRequest, payload);
    Decoder decoder;
    CHECK(decoder.Feed(std::span(bytes).first(3)));
    CHECK(!decoder.Next().has_value());
    CHECK(decoder.Feed(std::span(bytes).subspan(3, 4)));
    CHECK(!decoder.Next().has_value());
    CHECK(decoder.Feed(std::span(bytes).subspan(7, 2)));
    CHECK(!decoder.Next().has_value());
    CHECK(decoder.Feed(std::span(bytes).subspan(9)));
    const auto frame = decoder.Next();
    CHECK(frame.has_value());
    if (frame) {
        CHECK(frame->type == Type::ApduRequest);
        CHECK(frame->payload == payload);
    }
}

void MultipleFramesInOneRead() {
    const std::vector<std::uint8_t> first{1, 2, 3};
    const std::vector<std::uint8_t> second{0x90, 0x00};
    auto bytes = Encode(Type::ApduRequest, first);
    const auto tail = Encode(Type::ApduResponse, second);
    bytes.insert(bytes.end(), tail.begin(), tail.end());

    Decoder decoder;
    CHECK(decoder.Feed(bytes));
    const auto a = decoder.Next();
    const auto b = decoder.Next();
    CHECK(a && a->type == Type::ApduRequest && a->payload == first);
    CHECK(b && b->type == Type::ApduResponse && b->payload == second);
    CHECK(!decoder.Next());
    CHECK(!decoder.failed());
}

void MaximumPayload() {
    const std::vector<std::uint8_t> payload(kMaxPayload, 0xA5);
    const auto bytes = Encode(Type::ApduRequest, payload);
    CHECK(bytes.size() == kHeaderSize + kMaxPayload);
    Decoder decoder;
    CHECK(decoder.Feed(bytes));
    const auto frame = decoder.Next();
    CHECK(frame && frame->payload == payload);
}

void RejectInvalidFrames() {
    auto bytes = Encode(Type::Hello, {});
    bytes[0] = 'X';
    Decoder badMagic;
    CHECK(badMagic.Feed(bytes));
    CHECK(!badMagic.Next());
    CHECK(badMagic.failed());

    bytes = Encode(Type::Hello, {});
    bytes[4] = static_cast<std::uint8_t>(kVersion + 1);
    Decoder badVersion;
    CHECK(badVersion.Feed(bytes));
    CHECK(!badVersion.Next());
    CHECK(badVersion.failed());

    bytes = Encode(Type::Hello, {});
    bytes[5] = 0xFF;
    Decoder badType;
    CHECK(badType.Feed(bytes));
    CHECK(!badType.Next());
    CHECK(badType.failed());

    Decoder overflow;
    const std::vector<std::uint8_t> tooMuch(kMaxBuffered + 1, 0);
    CHECK(!overflow.Feed(tooMuch));
    CHECK(overflow.failed());
}

void RejectInvalidEncode() {
    bool rejected = false;
    try {
        const std::vector<std::uint8_t> payload(kMaxPayload + 1);
        (void)Encode(Type::ApduRequest, payload);
    } catch (const std::invalid_argument&) {
        rejected = true;
    }
    CHECK(rejected);
}

void NciCommandParsing() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> command{0x21, 0x03, 0x01, 0x00};
    PacketView packet;
    CHECK(Parse(command, packet));
    CHECK(packet.messageType == kMessageCommand);
    CHECK(packet.groupOrConnection == kRfGroup);
    CHECK(packet.opcode == kRfDiscover);
    CHECK(packet.payload.size() == 1 && packet.payload[0] == 0x00);

    const std::vector<std::uint8_t> data{0x10, 0x00, 0x02, 0xAA, 0xBB};
    CHECK(Parse(data, packet));
    CHECK(packet.messageType == kMessageData);
    CHECK(packet.moreFragments);
    CHECK(packet.groupOrConnection == 0);
    CHECK(packet.payload.size() == 2);

    // Octet 1 in a DATA packet is RFU and must be zero.
    const std::vector<std::uint8_t> nonzeroDataRfu{0x00, 0x01, 0x01, 0xAA};
    CHECK(!Parse(nonzeroDataRfu, packet));

    const std::vector<std::uint8_t> truncated{0x21, 0x03, 0x02, 0x00};
    CHECK(!Parse(truncated, packet));
    const std::vector<std::uint8_t> response{0x41, 0x03, 0x01, 0x00};
    CHECK(!Parse(response, packet)); // The HAL accepts host commands and data only.
}

void NciInitializationPackets() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> reset{0x40, 0x00, 0x03, 0x00, 0x10, 0x00};
    CHECK(CoreResetResponse() == reset);
    const std::vector<std::uint8_t> resetConfig{0x40, 0x00, 0x03, 0x00, 0x10, 0x01};
    CHECK(CoreResetResponse(0x01) == resetConfig);

    // CORE_INIT_RSP advertises only the implemented ISO-DEP RF interface.
    const std::vector<std::uint8_t> init{
        0x40, 0x01, 0x12,
        0x00,
        0x01, 0x00, 0x00, 0x00,
        0x01, 0x02,
        0x00,
        0x00, 0x00,
        0xFF,
        0x00, 0x00,
        0x00,
        0x00, 0x00, 0x00, 0x00
    };
    CHECK(CoreInitResponse() == init);

    const std::vector<std::uint8_t> oneCredit{0x60, 0x06, 0x03, 0x01, 0x00, 0x01};
    CHECK(ConnectionCreditsNotification(0, 1) == oneCredit);
    CHECK(ConnectionCreditsNotification(0x10, 1).empty());
}

void NciDynamicDiscoveryBatch() {
    using namespace WN::Nfc::Nci;
    const std::array<std::uint8_t, 2> atqa{0x00, 0x08};
    const std::vector<std::uint8_t> uidA{0x4F, 0x80, 0x69, 0x30};
    const std::vector<std::uint8_t> uidB{0x11, 0x22, 0x33, 0x44};
    const std::array<std::uint8_t, 9> ats{
        0x78, 0xF7, 0x91, 0x02, 0x43, 0x59, 0x53, 0x48, 0x44};
    
    // Other requested technologies are accepted but not scheduled by this
    // NFC-A ISO-DEP-only controller.
    const std::vector<RfDiscoveryConfiguration> requestedModes{
        {kRfTechModePollA, 1}, {kRfTechModePollB, 1},
        {kRfTechModePollF, 1}, {kRfTechModePollActive, 1}};
    const auto pn532Profile = BuildPn532PollProfile(requestedModes);
    CHECK(pn532Profile.size() == 2);
    CHECK(pn532Profile[0].first == 0x20);
    CHECK(pn532Profile[1].first == 0x00);
    const std::array<RfDiscoveryConfiguration, 1> onlyPollA{{
        {kRfTechModePollA, 1}
    }};
    const auto pollAWithoutFelicaRate = BuildPn532PollProfile(onlyPollA, 0x00);
    CHECK(pollAWithoutFelicaRate.size() == 2);

    const std::vector<std::uint8_t> mapPayload{
        0x02, kProtocolIsoDep, 0x03, kRfInterfaceIsoDep,
        kProtocolNfcDep, 0x03, kRfInterfaceNfcDep};
    std::vector<RfProtocolMapping> retainedMappings;
    CHECK(ParseRfProtocolMappings(mapPayload, retainedMappings));
    CHECK(retainedMappings.size() == 1);
    CHECK(retainedMappings[0].protocol == kProtocolIsoDep);
    CHECK(retainedMappings[0].interface == kRfInterfaceIsoDep);

    // Activation packet construction is tested here; the HAL uses this NTF
    // directly for a single endpoint and only uses discovery/select for batches.
    const auto singleActivation = TypeAActivatedNotificationForTarget(
        1, uidA, atqa, 0x20, ats);
    CHECK(!singleActivation.empty());
    CHECK(singleActivation[1] == kRfIntfActivated);

    // Two real endpoints produce a dynamic MORE -> LAST batch. IDs are
    // assigned by inventory order, not by hardcoded synthetic target roles.
    const auto first = TypeADiscoveryNotificationForTarget(
        1, uidA, atqa, 0x20, kDiscoverNtfMore);
    const auto second = TypeADiscoveryNotificationForTarget(
        2, uidB, atqa, 0x20, kDiscoverNtfLast);
    CHECK(!first.empty() && !second.empty());
    CHECK(first[3] == 1 && first[4] == kProtocolIsoDep);
    CHECK(second[3] == 2 && second[4] == kProtocolIsoDep);
    CHECK(first.back() == kDiscoverNtfMore);
    CHECK(second.back() == kDiscoverNtfLast);
    // Poll-A parameters include SEL_RES length followed by SEL_RES.
    CHECK(first[6] == 9);
    CHECK(first[7] == atqa[0] && first[8] == atqa[1]);
    CHECK(first[9] == uidA.size());
    CHECK(std::equal(uidA.begin(), uidA.end(), first.begin() + 10));
    CHECK(first[14] == 0x01);
    CHECK(first[15] == 0x20);
    CHECK(first.size() == 17);

    const std::vector<std::uint8_t> selectFirst{1, kProtocolIsoDep, kRfInterfaceIsoDep};
    const std::vector<std::uint8_t> selectSecond{2, kProtocolIsoDep, kRfInterfaceIsoDep};
    CHECK(IsIsoDepPollSelection(selectFirst, 1));
    CHECK(IsIsoDepPollSelection(selectSecond, 2));
    CHECK(!IsIsoDepPollSelection(selectSecond, 1));
    const std::vector<std::uint8_t> wrongInterface{1, kProtocolIsoDep, kRfInterfaceFrame};
    CHECK(!IsIsoDepPollSelection(wrongInterface, 1));
    const std::vector<std::uint8_t> wrongProtocol{1, kProtocolType2Tag, kRfInterfaceFrame};
    CHECK(!IsIsoDepPollSelection(wrongProtocol, 1));
    const std::vector<std::uint8_t> shortSelection{1, kProtocolIsoDep};
    const std::vector<std::uint8_t> longSelection{1, kProtocolIsoDep, kRfInterfaceIsoDep, 0};
    CHECK(!IsIsoDepPollSelection(shortSelection, 1));
    CHECK(!IsIsoDepPollSelection(longSelection, 1));

    NativeTarget native{};
    native.targetNumber = 2;
    native.pollType = 0x20;
    native.uid = uidB;
    native.atqa = atqa;
    native.sak = 0x20;
    native.ats.assign(ats.begin(), ats.end());
    CHECK(IsIsoDepTarget(native));
    CHECK(IsNfcAIsoDepTarget(native));
    native.ats.clear();
    CHECK(IsIsoDepTarget(native)); // General ISO-DEP classification may precede ATS.
    CHECK(!IsNfcAIsoDepTarget(native)); // This path requires genuine ATS.
    native.ats = {0x06, 0x75, 0x77, 0x81};
    native.sak = 0x00;
    CHECK(!IsIsoDepTarget(native));
    CHECK(!IsNfcAIsoDepTarget(native));
    native.sak = 0x20;
    native.pollType = 0x10; // ISO-DEP-capable MIFARE-family card.
    CHECK(IsIsoDepTarget(native));
    CHECK(IsNfcAIsoDepTarget(native));

    // Version-3 PN532 records retain TL and the real ATS after the UID.
    native.rawData = {2, 0x00, 0x08, 0x20, 4, 0x11, 0x22, 0x33, 0x44,
                      0x0A, 0x78, 0xF7, 0x91, 0x02, 0x43, 0x59, 0x53, 0x48, 0x44};
    CHECK(IsNfcAIsoDepTarget(native));
    const auto nativeDiscovery = Pn532DiscoveryNotificationForTarget(
        native, 1, kDiscoverNtfLast);
    CHECK(!nativeDiscovery.empty());
    const std::vector<RfProtocolMapping> isoDepMapping{
        {kProtocolIsoDep, 0x03, kRfInterfaceIsoDep}};
    std::uint8_t resolvedProtocol = 0, resolvedInterface = 0;
    CHECK(ResolveTargetProtocolInterface(native, isoDepMapping,
                                         resolvedProtocol, resolvedInterface));
    CHECK(resolvedProtocol == kProtocolIsoDep);
    CHECK(resolvedInterface == kRfInterfaceIsoDep);
    CHECK(!ResolveTargetProtocolInterface(native, {}, resolvedProtocol, resolvedInterface));

    // Regression fixture from the real PN532 inventory: AutoPoll reports the
    // MIFARE-family type 0x10, but SAK 0x20 plus the complete ATS proves ISO-DEP.
    NativeTarget observedCard{};
    observedCard.targetNumber = 1;
    observedCard.pollType = 0x10;
    observedCard.uid = {0x4F, 0xB3, 0xB3, 0x62};
    observedCard.atqa = {0x00, 0x08};
    observedCard.sak = 0x20;
    observedCard.ats.assign(ats.begin(), ats.end());
    observedCard.rawData = {
        0x01, 0x00, 0x08, 0x20, 0x04, 0x4F, 0xB3, 0xB3, 0x62,
        0x0A, 0x78, 0xF7, 0x91, 0x02, 0x43, 0x59, 0x53, 0x48, 0x44
    };
    CHECK(IsNfcAIsoDepTarget(observedCard));
    const auto observedDiscovery = Pn532DiscoveryNotificationForTarget(
        observedCard, 1, kDiscoverNtfLast);
    CHECK(!observedDiscovery.empty());
    CHECK(observedDiscovery[4] == kProtocolIsoDep);
    const auto observedActivation = TargetActivatedNotification(
        observedCard, 1, kProtocolIsoDep, kRfInterfaceIsoDep);
    CHECK(!observedActivation.empty());
    CHECK(observedActivation[5] == kProtocolIsoDep);

    native.pollType = 0x03; // Type-B ISO-DEP is deliberately out of scope.
    CHECK(!IsNfcAIsoDepTarget(native));
    CHECK(Pn532DiscoveryNotificationForTarget(
        native, 1, kDiscoverNtfLast).empty());

    // The SAK signal alone is insufficient when the retained raw record
    // contradicts the normalized target fields.
    native.rawData = {2, 0x00, 0x08, 0x00, 4, 0x11, 0x22, 0x33, 0x44};
    CHECK(!IsIsoDepTarget(native));
    native.rawData.clear();
    native.sak = 0x00;
    CHECK(!IsIsoDepTarget(native));
    native.sak = 0x20;
    native.pollType = 0x23;
    native.rawData = {2, 0x50, 0x12, 0x34, 0x56, 0x78,
                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 1, 0x00};
    CHECK(IsIsoDepTarget(native));
}
void NciRfProtocolMapping() {
    using namespace WN::Nfc::Nci;
    std::vector<RfProtocolMapping> mappings;
    const std::vector<std::uint8_t> valid{
        0x03,
        kProtocolIsoDep, 0x01, kRfInterfaceIsoDep, // Poll only.
        kProtocolUndetermined, 0x01, kRfInterfaceFrame,
        kProtocolType2Tag, 0x01, kRfInterfaceFrame
    };
    CHECK(ParseRfProtocolMappings(valid, mappings));
    CHECK(mappings.size() == 1); // Only the ISO-DEP mapping is retained.
    CHECK(GetRfInterfaceForProtocol(mappings, kProtocolIsoDep, true) == kRfInterfaceIsoDep);
    CHECK(GetRfInterfaceForProtocol(mappings, kProtocolIsoDep, false) == kRfInterfaceFrame);
    CHECK(GetRfInterfaceForProtocol(mappings, kProtocolUndetermined, true) == kRfInterfaceFrame);
    CHECK(GetRfInterfaceForProtocol(mappings, kProtocolType2Tag, true) == kRfInterfaceFrame);
    CHECK(GetRfInterfaceForProtocol(mappings, kProtocolType3Tag, true) == kRfInterfaceFrame);

    const std::vector<std::uint8_t> truncated{0x01, kProtocolIsoDep, 0x01};
    CHECK(!ParseRfProtocolMappings(truncated, mappings));
    CHECK(mappings.empty());
    const std::vector<std::uint8_t> noMode{0x01, kProtocolIsoDep, 0x00, kRfInterfaceIsoDep};
    CHECK(!ParseRfProtocolMappings(noMode, mappings));
    const std::vector<std::uint8_t> unsupportedMode{0x01, kProtocolIsoDep, 0x04, kRfInterfaceIsoDep};
    CHECK(!ParseRfProtocolMappings(unsupportedMode, mappings));
    const std::vector<std::uint8_t> unsupportedInterface{
        0x01, kProtocolIsoDep, 0x01, kRfInterfaceNfcDep
    };
    CHECK(!ParseRfProtocolMappings(unsupportedInterface, mappings));
    const std::vector<std::uint8_t> unsupportedNfcDep{
        0x01, kProtocolNfcDep, 0x01, kRfInterfaceFrame
    };
    CHECK(!ParseRfProtocolMappings(unsupportedNfcDep, mappings));
    const std::vector<std::uint8_t> duplicateProtocol{
        0x02,
        kProtocolIsoDep, 0x01, kRfInterfaceIsoDep,
        kProtocolIsoDep, 0x02, kRfInterfaceIsoDep
    };
    CHECK(!ParseRfProtocolMappings(duplicateProtocol, mappings));
    const std::vector<std::uint8_t> excessive{0x21};
    CHECK(!ParseRfProtocolMappings(excessive, mappings));
}

void NciRfDiscoveryConfigurations() {
    using namespace WN::Nfc::Nci;
    std::vector<RfDiscoveryConfiguration> configs;
    const std::vector<std::uint8_t> requested{
        0x03,
        kRfTechModePollA, 0x01,
        kRfTechModePollB, 0x03,
        kRfTechModePollF, 0x0A
    };
    CHECK(ParseRfDiscoveryConfigurations(requested, configs));
    CHECK(configs.size() == 3);
    const auto profile = BuildPn532PollProfile(configs);
    // This build polls NFC-A ISO-DEP only: explicit ISO14443-4A and the
    // narrow ISO-DEP-capable MIFARE-family fallback.
    CHECK(profile.size() == 2);
    CHECK(profile[0].first == 0x20 && profile[0].second == 0x01);
    CHECK(profile[1].first == 0x00 && profile[1].second == 0x01);

    const std::vector<std::uint8_t> noPoll{0x00};
    CHECK(ParseRfDiscoveryConfigurations(noPoll, configs));
    CHECK(configs.empty());
    CHECK(BuildPn532PollProfile(configs).empty());

    const std::vector<std::uint8_t> badFrequency{0x01, kRfTechModePollA, 0x00};
    CHECK(!ParseRfDiscoveryConfigurations(badFrequency, configs));
    // Android 12 sends a normal mixed poll/listen profile, including
    // NFC-V and proprietary listen entries. Accept the valid command but
    // translate only the NFC-A ISO-DEP poll modes supported by this build.
    const std::vector<std::uint8_t> android12Profile{
        0x06,
        kRfTechModePollA, 0x01,
        kRfTechModePollB, 0x01,
        kRfTechModePollF, 0x01,
        0x80, 0x01, // NFC-A passive listen
        0x06, 0x01, // NFC-V passive poll
        0xFF, 0x01  // Proprietary listen mode
    };
    CHECK(ParseRfDiscoveryConfigurations(android12Profile, configs));
    CHECK(configs.size() == 6);
    const auto android12PollProfile = BuildPn532PollProfile(configs);
    CHECK(android12PollProfile.size() == 2);
    CHECK(android12PollProfile[0].first == 0x20);
    CHECK(android12PollProfile[1].first == 0x00);

    const std::vector<std::uint8_t> validButUnimplementedActive{
        0x01, kRfTechModePollActive, 0x01
    };
    CHECK(ParseRfDiscoveryConfigurations(validButUnimplementedActive, configs));
    CHECK(BuildPn532PollProfile(configs).empty());

    const std::vector<std::uint8_t> reservedMode{0x01, 0x04, 0x01};
    CHECK(!ParseRfDiscoveryConfigurations(reservedMode, configs));
    const std::vector<std::uint8_t> duplicateMode{
        0x02, kRfTechModePollA, 0x01, kRfTechModePollA, 0x02
    };
    CHECK(!ParseRfDiscoveryConfigurations(duplicateMode, configs));
    const std::vector<std::uint8_t> truncated{0x01, kRfTechModePollA};
    CHECK(!ParseRfDiscoveryConfigurations(truncated, configs));
}

void NciT3tPollingParameters() {
    using namespace WN::Nfc::Nci;
    T3tPollingParameters parameters{};
    const std::vector<std::uint8_t> valid{0x12, 0x34, 0x01, 0x07};
    CHECK(ParseT3tPollingParameters(valid, parameters));
    CHECK(parameters.systemCode == 0x1234);
    CHECK(parameters.requestCode == 0x01);
    CHECK(parameters.timeSlotNumber == 0x07);

    const std::vector<std::uint8_t> noRequest{0xFF, 0xFF, 0x00, 0x00};
    CHECK(ParseT3tPollingParameters(noRequest, parameters));
    CHECK(parameters.systemCode == 0xFFFF);
    const std::vector<std::uint8_t> opaqueSensfParams{0x12, 0x34, 0xA5, 0xFE};
    CHECK(ParseT3tPollingParameters(opaqueSensfParams, parameters));
    CHECK(parameters.requestCode == 0xA5 && parameters.timeSlotNumber == 0xFE);
    const std::vector<std::uint8_t> shortCommand{0xFF, 0xFF, 0x00};
    CHECK(!ParseT3tPollingParameters(shortCommand, parameters));
}

void NciT3tPollingNotification() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> response{
        0x12, 0x01,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17
    };
    const auto notification = T3tPollingNotification(response);
    const auto expected = Control(
        kMessageNotification, kRfGroup, kRfT3tPolling,
        std::vector<std::uint8_t>{
            kStatusOk, 0x01, 0x10,
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
            0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17
        });
    CHECK(notification == expected);
    auto invalid = response;
    invalid[1] = 0x00;
    const auto failed = T3tPollingNotification(invalid);
    const auto expectedFailed = Control(
        kMessageNotification, kRfGroup, kRfT3tPolling,
        std::vector<std::uint8_t>{kStatusFailed});
    CHECK(failed == expectedFailed);
    CHECK(T3tPollingNotification(std::span<const std::uint8_t>{}) == expectedFailed);
}

void NciTypeBUndeterminedFrameActivation() {
    using namespace WN::Nfc::Nci;
    NativeTarget target{};
    target.targetNumber = 1;
    target.pollType = 0x03;
    target.rawData = {
        0x01,
        0x50, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00,
        0x00
    };
    CHECK(IsTypeBFrameTarget(target));
    const auto discovered = Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfMore);
    const auto expectedDiscovery = Control(
        kMessageNotification, kRfGroup, kRfDiscover,
        std::vector<std::uint8_t>{
            0x01, kProtocolUndetermined, kRfTechModePollB, 0x0C, 0x0B,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            kDiscoverNtfMore
        });
    CHECK(discovered == expectedDiscovery);
    const auto activated = TypeBFrameActivatedNotificationForTarget(
        1, std::span<const std::uint8_t>(target.rawData.data() + 1, 12));
    const auto expectedActivation = Control(
        kMessageNotification, kRfGroup, kRfIntfActivated,
        std::vector<std::uint8_t>{
            0x01, kRfInterfaceFrame, kProtocolUndetermined,
            kRfTechModePollB, 0x3E, 0x01, 0x0C, 0x0B,
            0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
            kRfTechModePollB, 0x00, 0x00, 0x00
        });
    CHECK(activated == expectedActivation);
    target.rawData.pop_back();
    CHECK(!IsTypeBFrameTarget(target));

    target.rawData.push_back(0x02); // Two real ATTRIB_RES bytes: Type-4B ISO-DEP.
    target.rawData.push_back(0x00);
    target.rawData.push_back(0x01);
    target.rawData[13] = 0x02;
    CHECK(IsIsoDepTarget(target));
    CHECK(!IsTypeBFrameTarget(target));
    const auto isoDiscovery = Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfMore);
    CHECK(!isoDiscovery.empty());
    const auto isoActivation = TypeBActivatedNotificationForTarget(
        1, std::span<const std::uint8_t>(target.rawData.data() + 1, 12),
        std::span<const std::uint8_t>(target.rawData.data() + 14, 2));
    CHECK(!isoActivation.empty());
}

void NciCoreInitCapabilities() {
    using namespace WN::Nfc::Nci;
    const auto response = CoreInitResponse();
    CHECK(response.size() == 21);
    CHECK(response[0] == 0x40 && response[1] == 0x01 && response[2] == 18);
    CHECK(response[3] == 0x00);
    CHECK(response[4] == 0x01); // Discovery Frequency Configuration supported.
    CHECK(response[5] == 0x00 && response[6] == 0x00 && response[7] == 0x00);
    CHECK(response[8] == 0x01);
    CHECK(response[9] == kRfInterfaceIsoDep); // ISO-DEP is the only advertised interface.
    CHECK(response[10] == 0x00); // No dynamic logical connections.
    CHECK(response[11] == 0x00 && response[12] == 0x00); // Listen routing unsupported.
    CHECK(response[13] == kMaxControlPayload);
    CHECK(response[14] == 0x00 && response[15] == 0x00); // No large-parameter segmentation.
    CHECK(response[16] == 0x00);
    CHECK(response[17] == 0x00 && response[18] == 0x00 &&
          response[19] == 0x00 && response[20] == 0x00);
}

void NciTypeBFrameParameters() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> atqb{
        0x50, 0x01, 0x02, 0x03, 0x04, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00
    };
    const auto discovery = TypeBDiscoveryNotificationForTarget(
        1, atqb, kDiscoverNtfLast, kProtocolUndetermined);
    const std::vector<std::uint8_t> expectedDiscovery{
        0x61, 0x03, 0x11,
        0x01, kProtocolUndetermined, kRfTechModePollB, 0x0C, 0x0B,
        0x01, 0x02, 0x03, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        kDiscoverNtfLast
    };
    CHECK(discovery == expectedDiscovery);

    const auto activated = TypeBFrameActivatedNotificationForTarget(1, atqb);
    const std::vector<std::uint8_t> expectedActivation{
        0x61, 0x05, 0x17,
        0x01, kRfInterfaceFrame, kProtocolUndetermined, kRfTechModePollB,
        0x3E, 0x01, 0x0C, 0x0B,
        0x01, 0x02, 0x03, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        kRfTechModePollB, 0x00, 0x00, 0x00
    };
    CHECK(activated == expectedActivation);
    CHECK(TypeBFrameActivatedNotificationForTarget(
        1, std::span<const std::uint8_t>(atqb).subspan(1)).empty());
}

void NciFelicaPollRateConfiguration() {
    using namespace WN::Nfc::Nci;
    const std::array<RfDiscoveryConfiguration, 1> pollF{{
        {kRfTechModePollF, 1}
    }};
    CHECK(BuildPn532PollProfile(pollF, 0x01).empty());
    CHECK(BuildPn532PollProfile(pollF, 0x02).empty());
    CHECK(BuildPn532PollProfile(pollF, 0x00).empty());
}

void NciNfcDepDiscoveryAndActivation() {
    using namespace WN::Nfc::Nci;
    NativeTarget typeA{};
    typeA.targetNumber = 1;
    typeA.pollType = 0x40;
    typeA.uid = {0x04, 0x11, 0x22, 0x33};
    typeA.atqa = {0x04, 0x00};
    typeA.sak = 0x40;
    typeA.rawData = {0x01, 0x04, 0x00, 0x40, 0x04, 0x04, 0x11, 0x22, 0x33};
    CHECK(IsNfcDepTarget(typeA));
    const auto discoveredA = Pn532DiscoveryNotificationForTarget(
        typeA, 1, kDiscoverNtfLast);
    const auto expectedA = TypeADiscoveryNotificationForProtocol(
        1, kProtocolNfcDep, typeA.uid, typeA.atqa, typeA.sak, kDiscoverNtfLast);
    CHECK(discoveredA == expectedA);

    const std::vector<std::uint8_t> atrResponse{
        0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,0x09,0x0A,
        0x00,0x00,0x01,0x00,0x00
    };
    const std::vector<std::uint8_t> techParamsA{
        0x04,0x00,0x04,0x04,0x11,0x22,0x33,0x01,0x40
    };
    const auto activatedA = NfcDepActivatedNotificationForTarget(
        1, kRfTechModePollA, 0, techParamsA, atrResponse);
    CHECK(!activatedA.empty());
    CHECK(activatedA[0] == 0x61 && activatedA[1] == 0x05);
    CHECK(activatedA[4] == kRfInterfaceNfcDep);
    CHECK(activatedA[5] == kProtocolNfcDep);
    CHECK(activatedA[6] == kRfTechModePollA);
    CHECK(activatedA[7] == kMaxDataPacketPayload);
    CHECK(activatedA[19] == kRfTechModePollA);
    CHECK(activatedA[20] == 0 && activatedA[21] == 0);
    CHECK(activatedA[22] == atrResponse.size() + 1);
    CHECK(activatedA[23] == atrResponse.size());
    CHECK(std::equal(atrResponse.begin(), atrResponse.end(), activatedA.begin() + 24));

    NativeTarget typeF{};
    typeF.targetNumber = 1;
    typeF.pollType = 0x41;
    typeF.rawData = {
        0x01,0x12,0x01,
        0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
        0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17
    };
    CHECK(IsNfcDepTarget(typeF));
    const auto discoveredF = Pn532DiscoveryNotificationForTarget(
        typeF, 2, kDiscoverNtfLast);
    CHECK(!discoveredF.empty());
    CHECK(discoveredF[4] == kProtocolNfcDep);
    CHECK(discoveredF[5] == kRfTechModePollF);
    typeF.rawData.pop_back();
    CHECK(!IsNfcDepTarget(typeF));
}

void NciType3FelicaFrameActivation() {
    using namespace WN::Nfc::Nci;
    NativeTarget target{};
    target.targetNumber = 1;
    target.pollType = 0x11;
    target.rawData = {
        0x01, 0x12, 0x01,
        0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
        0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17
    };
    CHECK(IsType3FrameTarget(target));
    const std::vector<std::uint8_t> sensfResponse(
        target.rawData.begin() + 3, target.rawData.end());
    const auto discovered = Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfMore);
    const auto expectedDiscovery = Control(
        kMessageNotification, kRfGroup, kRfDiscover,
        std::vector<std::uint8_t>{
            0x01, kProtocolType3Tag, kRfTechModePollF, 0x12,
            0x01, 0x10,
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
            0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
            kDiscoverNtfMore
        });
    CHECK(discovered == expectedDiscovery);
    const auto activated = Type3FrameActivatedNotificationForTarget(
        1, 1, sensfResponse);
    const auto expectedActivation = Control(
        kMessageNotification, kRfGroup, kRfIntfActivated,
        std::vector<std::uint8_t>{
            0x01, kRfInterfaceFrame, kProtocolType3Tag, kRfTechModePollF,
            0x3E, 0x01, 0x12, 0x01, 0x10,
            0x01, 0x02, 0x03, 0x04, 0x05, 0x06, 0x07, 0x08,
            0x10, 0x11, 0x12, 0x13, 0x14, 0x15, 0x16, 0x17,
            kRfTechModePollF, 0x01, 0x01, 0x00
        });
    CHECK(activated == expectedActivation);
    target.rawData.pop_back();
    CHECK(!IsType3FrameTarget(target));
}

void NciType1JewelFrameActivation() {
    using namespace WN::Nfc::Nci;
    NativeTarget target{};
    target.targetNumber = 1;
    target.pollType = 0x04;
    target.atqa = {0x04, 0x00};
    target.rawData = {0x01, 0x04, 0x00, 0x92, 0x2E, 0x58, 0x32};
    CHECK(IsType1FrameTarget(target));
    const auto discovered = Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfMore);
    const std::vector<std::uint8_t> expectedDiscovery{
        0x61, 0x03, 0x09,
        0x01, kProtocolType1Tag, kRfTechModePollA, 0x04,
        0x04, 0x00, 0x00, 0x00, kDiscoverNtfMore
    };
    CHECK(discovered == expectedDiscovery);
    const auto activated = Type1FrameActivatedNotificationForTarget(1, target.atqa);
    const std::vector<std::uint8_t> expectedActivation{
        0x61, 0x05, 0x0F,
        0x01, kRfInterfaceFrame, kProtocolType1Tag, kRfTechModePollA,
        0x3E, 0x01, 0x04, 0x04, 0x00, 0x00, 0x00,
        kRfTechModePollA, 0x00, 0x00, 0x00
    };
    CHECK(activated == expectedActivation);
    target.rawData.pop_back();
    CHECK(!IsType1FrameTarget(target));
}

void NciType2FrameActivation() {
    using namespace WN::Nfc::Nci;
    NativeTarget target{};
    target.targetNumber = 1;
    target.pollType = 0x10;
    target.uid = {0x04, 0xA1, 0xB2, 0xC3};
    target.atqa = {0x00, 0x04};
    target.sak = 0x00;
    target.rawData = {0x01, 0x00, 0x04, 0x00, 0x04, 0x04, 0xA1, 0xB2, 0xC3};
    CHECK(IsType2FrameTarget(target));
    const auto activated = TypeAFrameActivatedNotificationForTarget(
        1, target.uid, target.atqa, target.sak);
    const std::vector<std::uint8_t> expected{
        0x61, 0x05, 0x14,
        0x01, 0x01, 0x02, 0x00, 0x3E, 0x01, 0x09,
        0x00, 0x04, 0x04, 0x04, 0xA1, 0xB2, 0xC3, 0x01, 0x00,
        0x00, 0x00, 0x00, 0x00
    };
    CHECK(activated == expected);
    target.sak = 0x08;
    target.rawData[3] = 0x08;
    CHECK(!IsType2FrameTarget(target));
    CHECK(IsMifareFrameTarget(target));
    CHECK(TypeAFrameActivatedNotificationForTarget(
        1, target.uid, target.atqa, target.sak).empty());
    const auto mifareActivation = TypeAFrameActivatedNotificationForProtocol(
        1, kProtocolMifare, target.uid, target.atqa, target.sak);
    const std::vector<std::uint8_t> expectedMifare{
        0x61, 0x05, 0x14,
        0x01, kRfInterfaceFrame, kProtocolMifare, kRfTechModePollA,
        0x3E, 0x01, 0x09,
        0x00, 0x04, 0x04, 0x04, 0xA1, 0xB2, 0xC3, 0x01, 0x08,
        kRfTechModePollA, 0x00, 0x00, 0x00
    };
    CHECK(mifareActivation == expectedMifare);
    const auto discovered = Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfLast);
    CHECK(!discovered.empty() && discovered[4] == kProtocolMifare);
    target.sak = 0x40;
    target.rawData[3] = 0x40;
    CHECK(!IsMifareFrameTarget(target));
    CHECK(Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfLast).empty());
}

void NciNativeAtsValidation() {
    using namespace WN::Nfc::Nci;
    // PN532 AutoPoll ISO14443-4A returns ATS beginning at T0; TL is not stored.
    const std::vector<std::uint8_t> ats{
        0x78, 0xF7, 0x91, 0x02, 0x43, 0x59, 0x53, 0x48, 0x44
    };
    CHECK(IsValidAtsResponseParameters(ats));
    CHECK(IsValidAtsResponseParameters({})); // Empty means no ATS bytes were supplied.
    const std::vector<std::uint8_t> truncated{0x78, 0xF7, 0x91};
    CHECK(!IsValidAtsResponseParameters(truncated));
    const std::vector<std::uint8_t> invalidFsci{0x79, 0xF7, 0x91, 0x02};
    CHECK(!IsValidAtsResponseParameters(invalidFsci));

    const std::array<std::uint8_t, 2> atqa{0x00, 0x08};
    const std::vector<std::uint8_t> uid{0x4F, 0x80, 0x69, 0x30};
    const std::vector<std::uint8_t> activated{
        0x61, 0x05, 0x1E,
        0x01, 0x02, 0x04, 0x00, 0xF0, 0x01, 0x09,
        0x00, 0x08, 0x04, 0x4F, 0x80, 0x69, 0x30, 0x01, 0x20,
        0x00, 0x00, 0x00, 0x0A, 0x09,
        0x78, 0xF7, 0x91, 0x02, 0x43, 0x59, 0x53, 0x48, 0x44
    };
    CHECK(TypeAActivatedNotificationForTarget(
        1, uid, atqa, 0x20, ats) == activated);
    CHECK(TypeAActivatedNotificationForTarget(
        1, uid, atqa, 0x20, truncated).empty());
    const std::vector<std::uint8_t> activationWithoutAts{
        0x61, 0x05, 0x15,
        0x01, 0x02, 0x04, 0x00, 0xF0, 0x01, 0x09,
        0x00, 0x08, 0x04, 0x4F, 0x80, 0x69, 0x30, 0x01, 0x20,
        0x00, 0x00, 0x00, 0x01, 0x00
    };
    CHECK(TypeAActivatedNotificationForTarget(
        1, uid, atqa, 0x20, {}).empty() == false);
    CHECK(TypeAActivatedNotificationForTarget(
        1, uid, atqa, 0x20, {}) == activationWithoutAts);
    const std::vector<std::uint8_t> invalidUid{0x01, 0x02, 0x03};
    CHECK(TypeAActivatedNotificationForTarget(
        1, invalidUid, atqa, 0x20, ats).empty());
}

void NciDiscoveryPackets() {
    using namespace WN::Nfc::Nci;
    const std::array<std::uint8_t, 2> atqa{0x00, 0x04};
    const std::vector<std::uint8_t> uid{0x4F, 0x80, 0x69, 0x30};
    const std::array<std::uint8_t, 9> ats{
        0x78, 0xF7, 0x91, 0x02, 0x43, 0x59, 0x53, 0x48, 0x44};

    const auto firstMore = TypeADiscoveryNotificationForTarget(
        1, uid, atqa, 0x20, kDiscoverNtfMore);
    const auto secondLast = TypeADiscoveryNotificationForTarget(
        2, uid, atqa, 0x20, kDiscoverNtfLast);
    CHECK(!firstMore.empty() && !secondLast.empty());
    CHECK(firstMore[3] == 1 && firstMore[4] == kProtocolIsoDep);
    CHECK(secondLast[3] == 2 && secondLast[4] == kProtocolIsoDep);
    CHECK(firstMore.back() == kDiscoverNtfMore);
    CHECK(secondLast.back() == kDiscoverNtfLast);

    const auto activation = TypeAActivatedNotificationForTarget(2, uid, atqa, 0x20, ats);
    CHECK(!activation.empty());
    CHECK(activation[3] == 2);
    CHECK(activation[4] == kRfInterfaceIsoDep);

    // A non-ISO-DEP NFC-A target with SAK 0x00 is classified as Type 2.
    const std::vector<std::uint8_t> shortUid{0x12, 0x34, 0x56, 0x78, 0x9A};
    CHECK(TypeADiscoveryNotificationForTarget(
        3, shortUid, atqa, 0x00, kDiscoverNtfLast).empty());

    const std::vector<std::uint8_t> invalidUid{0x01, 0x02, 0x03};
    CHECK(TypeADiscoveryNotificationForTarget(
        1, invalidUid, atqa, 0x20, kDiscoverNtfLast).empty());
    const auto nonIsoDep = TypeADiscoveryNotificationForTarget(
        1, uid, atqa, 0x00, kDiscoverNtfLast);
    CHECK(!nonIsoDep.empty());
    CHECK(nonIsoDep[4] == kProtocolType2Tag);

    const std::vector<std::uint8_t> deactivated{0x61, 0x06, 0x02, 0x00, 0x02};
    CHECK(DeactivationNotification(0x00, 0x02) == deactivated);
    CHECK(DeactivationNotification(0x01, 0x00) ==
          std::vector<std::uint8_t>({0x61, 0x06, 0x02, 0x01, 0x00}));
    CHECK(DeactivationNotification(0x02, 0x00) ==
          std::vector<std::uint8_t>({0x61, 0x06, 0x02, 0x02, 0x00}));
    CHECK(DeactivationNotification(0x03, 0x00) ==
          std::vector<std::uint8_t>({0x61, 0x06, 0x02, 0x03, 0x00}));
    CHECK(CoreInterfaceErrorNotification(kStatusRfTransmissionError) ==
          std::vector<std::uint8_t>({0x60, 0x08, 0x02, 0xB0, 0x00}));
    CHECK(CoreInterfaceErrorNotification(kStatusRfProtocolError) ==
          std::vector<std::uint8_t>({0x60, 0x08, 0x02, 0xB1, 0x00}));
    CHECK(CoreInterfaceErrorNotification(kStatusRfTimeoutError) ==
          std::vector<std::uint8_t>({0x60, 0x08, 0x02, 0xB2, 0x00}));
    CHECK(!RetainsTargetAfterDeactivation(0x00)); // Idle releases the active inventory.
    CHECK(RetainsTargetAfterDeactivation(0x01));  // Sleep retains the target for re-selection.
    CHECK(RetainsTargetAfterDeactivation(0x02));  // Sleep_AF retains the target.
    CHECK(!RetainsTargetAfterDeactivation(0x03)); // Discovery starts with a fresh inventory.
    CHECK(IsPollDeactivationSupported(0x01, kProtocolIsoDep, kRfInterfaceIsoDep));
    CHECK(IsPollDeactivationSupported(0x01, kProtocolType2Tag, kRfInterfaceFrame));
    CHECK(IsPollDeactivationSupported(0x01, kProtocolType3Tag, kRfInterfaceFrame));
    CHECK(IsPollDeactivationSupported(0x01, kProtocolUndetermined, kRfInterfaceFrame));
    CHECK(IsPollDeactivationSupported(0x02, kProtocolNfcDep, kRfInterfaceNfcDep));
    CHECK(!IsPollDeactivationSupported(0x02, kProtocolIsoDep, kRfInterfaceIsoDep));
    CHECK(!IsPollDeactivationSupported(0x01, kProtocolType1Tag, kRfInterfaceFrame));
    CHECK(!IsPollDeactivationSupported(0x02, kProtocolType2Tag, kRfInterfaceFrame));
    NativeTarget pn532Target1{};
    pn532Target1.targetNumber = 1;
    NativeTarget pn532Target2{};
    pn532Target2.targetNumber = 2;
    const std::vector<NativeTarget> pn532Targets{pn532Target1, pn532Target2};
    CHECK(BuildPn532SleepingTargetMask(pn532Targets, 2) == 0x01);
    CHECK(BuildPn532SleepingTargetMask(pn532Targets, 1) == 0x02);
    CHECK(BuildPn532SleepingTargetMask(pn532Targets, 0) == 0x03);
    CHECK(BuildPn532SleepingTargetMask(
              std::vector<NativeTarget>{pn532Target1}, 2) == 0x01);
    CHECK(FrameDataPayload(std::vector<std::uint8_t>{0x30, 0x04}) ==
          std::vector<std::uint8_t>({0x30, 0x04, 0x00}));
    CHECK(FrameDataPayload(std::span<const std::uint8_t>{},
                           kStatusRfFrameCorrupted) ==
          std::vector<std::uint8_t>({0x02}));
}
void Pn532AutoPollTechnologyDiscovery() {
    using namespace WN::Nfc::Nci;
    NativeTarget target{};
    target.targetNumber = 1;
    target.pollType = 0x10;
    target.rawData = {1, 0x00, 0x08, 0x00, 4, 0x11, 0x22, 0x33, 0x44};
    auto packet = Pn532DiscoveryNotificationForTarget(target, 1, kDiscoverNtfLast);
    CHECK(!packet.empty());
    CHECK(packet[4] == kProtocolType2Tag);
    CHECK(packet[5] == kRfTechModePollA);

    target = {};
    target.targetNumber = 1;
    target.pollType = 0x40; // Passive NFC-DEP on NFC-A is not yet activated.
    target.rawData = {1, 0x00, 0x04, 0x40, 4, 0x11, 0x22, 0x33, 0x44};
    CHECK(Pn532DiscoveryNotificationForTarget(
        target, 1, kDiscoverNtfLast).empty());

    target = {};
    target.targetNumber = 1;
    target.pollType = 0x23;
    target.rawData = {1, 0x50, 0x12, 0x34, 0x56, 0x78,
                      0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 1, 0x00};
    packet = Pn532DiscoveryNotificationForTarget(target, 2, kDiscoverNtfLast);
    CHECK(!packet.empty());
    CHECK(packet[4] == kProtocolIsoDep);
    CHECK(packet[5] == kRfTechModePollB);
    CHECK(packet[6] == 12);
    CHECK(packet[7] == 11);
    CHECK(packet[8] == 0x12); // NCI omits the ATQB 0x50 response code.

    // ISO14443-4B activation carries the exact ATQB and ATTRIB_RES bytes.
    const std::vector<std::uint8_t> atqb{
        0x50,0x12,0x34,0x56,0x78,0x00,0x00,0x00,0x00,0x00,0x00,0x00
    };
    const std::vector<std::uint8_t> attrib{0x00};
    const auto typeBActivation = TypeBActivatedNotificationForTarget(2, atqb, attrib);
    CHECK(!typeBActivation.empty());
    CHECK(typeBActivation[1] == kRfIntfActivated);
    CHECK(typeBActivation[3] == 2);
    CHECK(typeBActivation[4] == kRfInterfaceIsoDep);
    CHECK(typeBActivation[5] == kProtocolIsoDep);
    CHECK(typeBActivation[6] == kRfTechModePollB);
    CHECK(typeBActivation[10] == 11);
    CHECK(typeBActivation[typeBActivation.size() - 2] == 1);
    CHECK(typeBActivation.back() == 0x00);

    target = {};
    target.targetNumber = 1;
    target.pollType = 0x11;
    target.rawData = {1, 18, 0x01,
                      0x01,0x02,0x03,0x04,0x05,0x06,0x07,0x08,
                      0x10,0x11,0x12,0x13,0x14,0x15,0x16,0x17};
    packet = Pn532DiscoveryNotificationForTarget(target, 1, kDiscoverNtfLast);
    CHECK(!packet.empty());
    CHECK(packet[4] == kProtocolType3Tag);
    CHECK(packet[5] == kRfTechModePollF);
    CHECK(packet[6] == 18);
    CHECK(packet[7] == 1);
    CHECK(packet[8] == 16);

    target = {};
    target.targetNumber = 1;
    target.pollType = 0x04;
    target.rawData = {1, 0x00, 0x04, 0xA1, 0xB2, 0xC3, 0xD4};
    packet = Pn532DiscoveryNotificationForTarget(target, 1, kDiscoverNtfLast);
    CHECK(!packet.empty());
    CHECK(packet[4] == kProtocolType1Tag);
    CHECK(packet[5] == kRfTechModePollA);
    CHECK(packet[6] == 4);

    // A 0x10 MIFARE poll result with an ISO-DEP SAK is inconsistent.
    // Do not advertise it as MIFARE or silently promote it to ISO-DEP.
    target = {};
    target.targetNumber = 1;
    target.pollType = 0x10;
    target.rawData = {1, 0x00, 0x08, 0x20, 4, 0x11, 0x22, 0x33, 0x44};
    packet = Pn532DiscoveryNotificationForTarget(target, 1, kDiscoverNtfLast);
    CHECK(packet.empty());

    target = {};
    target.targetNumber = 1;
    target.pollType = 0x20;
    target.rawData = {1, 0x00, 0x08, 0x20, 4, 0x11, 0x22, 0x33, 0x44,
                      0x02, 0x00};
    packet = Pn532DiscoveryNotificationForTarget(target, 1, kDiscoverNtfLast);
    CHECK(!packet.empty());
    CHECK(packet[4] == kProtocolIsoDep);

    target = {};
    target.targetNumber = 1;
    target.pollType = 0x12; // FeliCa 424 kbps with system code present.
    target.rawData = {1, 20, 0x01,
                      0x21,0x22,0x23,0x24,0x25,0x26,0x27,0x28,
                      0x30,0x31,0x32,0x33,0x34,0x35,0x36,0x37,
                      0xFE,0x00};
    packet = Pn532DiscoveryNotificationForTarget(target, 1, kDiscoverNtfLast);
    CHECK(!packet.empty());
    CHECK(packet[7] == 2);
    CHECK(packet[8] == 18);
}

void NciSingleEndpointAutoActivation() {
    using namespace WN::Nfc::Nci;

    // PN532 AutoPoll type 0x20 means Type-A ISO14443-4 activation has
    // completed: the raw record contains TL + ATS, and ATS parameters are
    // preserved separately without the TL octet.
    NativeTarget isoDep{};
    isoDep.targetNumber = 1;
    isoDep.pollType = 0x20;
    isoDep.rawData = {1, 0x00, 0x04, 0x20, 4,
                      0xEF, 0x17, 0x10, 0xD6, 0x02, 0x05};
    isoDep.uid = {0xEF, 0x17, 0x10, 0xD6};
    isoDep.atqa = {0x00, 0x04};
    isoDep.sak = 0x20;
    isoDep.ats = {0x05};

    const std::array<RfProtocolMapping, 1> mappings{{
        {kProtocolIsoDep, static_cast<std::uint8_t>(kRfMapModePoll | kRfMapModeListen),
         kRfInterfaceIsoDep}
    }};
    std::uint8_t protocol = 0;
    std::uint8_t rfInterface = 0;
    CHECK(ResolveTargetProtocolInterface(
        isoDep, mappings, protocol, rfInterface));
    CHECK(protocol == kProtocolIsoDep);
    CHECK(rfInterface == kRfInterfaceIsoDep);

    const auto activated = TargetActivatedNotification(
        isoDep, 1, protocol, rfInterface);
    CHECK(!activated.empty());
    CHECK(activated[0] == 0x61 && activated[1] == kRfIntfActivated);
    CHECK(activated[3] == 1);
    CHECK(activated[4] == kRfInterfaceIsoDep);
    CHECK(activated[5] == kProtocolIsoDep);
    CHECK(activated[activated.size() - 3] == 0x02);
    CHECK(activated[activated.size() - 2] == 0x01);
    CHECK(activated.back() == 0x05);

    // A Type-A ISO-DEP SAK without a physical ATS is not an activated ISO-DEP
    // endpoint. The NFCC must report activation failure, not send empty ATS.
    NativeTarget noAts = isoDep;
    noAts.ats.clear();
    CHECK(TargetActivatedNotification(
        noAts, 1, kProtocolIsoDep, kRfInterfaceIsoDep).empty());
    const std::vector<std::uint8_t> activationFailed{
        0x60, kCoreGenericError, 0x01, kStatusActivationFailed
    };
    CHECK(CoreGenericErrorNotification(kStatusActivationFailed) == activationFailed);

    // The one-target path also auto-activates supported Frame endpoints. NCI's
    // default mapping for a protocol without an explicit map is Frame.
    NativeTarget type2{};
    type2.targetNumber = 1;
    type2.pollType = 0x10;
    type2.rawData = {1, 0x00, 0x08, 0x00, 4, 0x11, 0x22, 0x33, 0x44};
    type2.uid = {0x11, 0x22, 0x33, 0x44};
    type2.atqa = {0x00, 0x08};
    type2.sak = 0x00;
    CHECK(!ResolveTargetProtocolInterface(type2, {}, protocol, rfInterface));
    // The low-level Frame encoder remains available for later milestones, but
    // the active controller capability/mapping path cannot select or advertise it.
}

void NciDataPacketFragmentation() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> firstPayload{0x00, 0xA4, 0x04};
    const std::vector<std::uint8_t> secondPayload{0x00, 0x01, 0x02};
    const auto first = DataPacket(firstPayload, 0, true);
    const auto second = DataPacket(secondPayload, 0, false);

    PacketView packet;
    CHECK(Parse(first, packet));
    CHECK(packet.messageType == kMessageData && packet.moreFragments);
    CHECK(packet.groupOrConnection == 0 && packet.payload.size() == firstPayload.size() &&
          std::equal(packet.payload.begin(), packet.payload.end(), firstPayload.begin()));
    CHECK(Parse(second, packet));
    CHECK(packet.messageType == kMessageData && !packet.moreFragments);
    CHECK(packet.groupOrConnection == 0 && packet.payload.size() == secondPayload.size() &&
          std::equal(packet.payload.begin(), packet.payload.end(), secondPayload.begin()));

    const std::vector<std::uint8_t> payload{0x90, 0x00, 0xA5};
    const std::vector<std::uint8_t> expected{0x10, 0x00, 0x03, 0x90, 0x00, 0xA5};
    CHECK(DataPacket(payload, 0, true) == expected);
    CHECK(DataPacket(payload, 1, false)[0] == 0x01);

    const std::vector<std::uint8_t> empty;
    const std::vector<std::uint8_t> emptyPresenceCheck{0x00, 0x00, 0x00};
    CHECK(DataPacket(empty, 0) == emptyPresenceCheck);
    CHECK(Parse(emptyPresenceCheck, packet));
    CHECK(packet.messageType == kMessageData && packet.payload.empty());
    CHECK(DataPacket(std::vector<std::uint8_t>(256), 0).empty());
}

void NciApduReassembly() {
    using namespace WN::Nfc::Nci;
    CHECK(kMaxIsoDepTransceiveLength == std::uint8_t{62});
    CHECK(kMaxReassembledApdu == static_cast<std::size_t>(kMaxIsoDepTransceiveLength));
    DataReassembler reassembler;
    std::vector<std::uint8_t> complete;
    const std::vector<std::uint8_t> first{0x00, 0xA4, 0x04};
    const std::vector<std::uint8_t> second{0x00, 0x05, 0xD2, 0x76, 0x00};
    PacketView packet{kMessageData, true, 0, 0, first};
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Incomplete);
    CHECK(complete.empty());
    CHECK(reassembler.buffered() == first.size());

    packet.payload = second;
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Complete);
    const std::vector<std::uint8_t> expected{0x00, 0xA4, 0x04, 0x00, 0x05, 0xD2, 0x76, 0x00};
    CHECK(complete == expected);
    CHECK(reassembler.buffered() == 0);

    // A chained APDU cannot change NCI connection IDs mid-stream.
    packet.payload = first;
    packet.moreFragments = true;
    packet.groupOrConnection = 0;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Incomplete);
    packet.payload = second;
    packet.moreFragments = false;
    packet.groupOrConnection = 1;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::InvalidPacket);
    CHECK(reassembler.buffered() == 0);
    packet.groupOrConnection = 0;

    // A complete APDU must not leak into the next transaction.
    packet.payload = first;
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Complete);
    CHECK(complete == first);

    // Enforce the internal reassembly ceiling; the PN532 HIDL config advertises 62-byte APDUs.
    const std::vector<std::uint8_t> maximum(kMaxReassembledApdu, 0x5A);
    packet.payload = maximum;
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Complete);
    CHECK(complete.size() == kMaxReassembledApdu);

    const std::vector<std::uint8_t> tooLarge(1, 0x00);
    packet.payload = std::vector<std::uint8_t>(kMaxReassembledApdu + 1, 0x5A);
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::TooLarge);
    CHECK(reassembler.buffered() == 0);
    CHECK(complete.empty());

    // A chained APDU may not exceed the same 62-byte limit across fragments.
    packet.payload = maximum;
    packet.moreFragments = true;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Incomplete);
    packet.payload = tooLarge;
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::TooLarge);
    CHECK(reassembler.buffered() == 0);
    CHECK(complete.empty());

    // Android's I_BLOCK presence check is an empty NCI DATA payload and
    // must be delivered as a complete zero-byte transaction, not discarded.
    packet.messageType = kMessageData;
    packet.groupOrConnection = 0;
    packet.moreFragments = false;
    packet.payload = {}; // empty NCI DATA payload
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Complete);
    CHECK(complete.empty());

    packet.messageType = kMessageCommand;
    packet.payload = first;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::InvalidPacket);
    CHECK(reassembler.buffered() == 0);
}

void NciApduResponseFragmentation() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> response(500, 0xA5);
    const auto fragments = FragmentData(response, 0);
    CHECK(fragments.size() == 3);
    PacketView packet;
    CHECK(Parse(fragments[0], packet));
    CHECK(packet.moreFragments && packet.payload.size() == kMaxDataPacketPayload);
    CHECK(Parse(fragments[1], packet));
    CHECK(packet.moreFragments && packet.payload.size() == kMaxDataPacketPayload);
    CHECK(Parse(fragments[2], packet));
    CHECK(!packet.moreFragments && packet.payload.size() == 20);

    const std::vector<std::uint8_t> empty;
    const auto emptyFragments = FragmentData(empty);
    CHECK(emptyFragments.size() == 1);
    CHECK(Parse(emptyFragments.front(), packet));
    CHECK(!packet.moreFragments && packet.payload.empty());
    CHECK(FragmentData(response, 0x10).empty());
    const std::vector<std::uint8_t> frameResponse(63, 0xA5);
    const auto frameFragments = FragmentData(frameResponse, 0, 0x3E);
    CHECK(frameFragments.size() == 2);
    CHECK(Parse(frameFragments[0], packet));
    CHECK(packet.moreFragments && packet.payload.size() == 0x3E);
    CHECK(Parse(frameFragments[1], packet));
    CHECK(!packet.moreFragments && packet.payload.size() == 1);
}

}  // namespace

int main() {
    ActivationFailureReopensDiscoveryGate();
    EmptyFrame();
    FrameInterfaceWireTypes();
    FragmentedHeaderAndPayload();
    MultipleFramesInOneRead();
    MaximumPayload();
    RejectInvalidFrames();
    RejectInvalidEncode();
    NciCommandParsing();
    NciInitializationPackets();
    NciRfProtocolMapping();
    NciT3tPollingParameters();
    NciRfDiscoveryConfigurations();
    NciNativeAtsValidation();
    NciType2FrameActivation();
    NciType1JewelFrameActivation();
    NciType3FelicaFrameActivation();
    NciNfcDepDiscoveryAndActivation();
    NciTypeBFrameParameters();
    NciCoreInitCapabilities();
    NciFelicaPollRateConfiguration();
    NciTypeBUndeterminedFrameActivation();
    NciT3tPollingNotification();
    NciDiscoveryPackets();
    NciSingleEndpointAutoActivation();
    NciDynamicDiscoveryBatch();
    Pn532AutoPollTechnologyDiscovery();
    NciDataPacketFragmentation();
    NciApduReassembly();
    NciApduResponseFragmentation();
    if (failures) {
        std::cerr << failures << " NFC protocol test(s) failed\n";
        return 1;
    }
    std::cout << "All NFC protocol and NCI tests passed\n";
    return 0;
}
