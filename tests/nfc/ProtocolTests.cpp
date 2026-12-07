// WSA-Next © 2026 Marek Wesołowski - wesmar
// Portable NFC wire-protocol and NCI packet tests. No reader, card, Android image or network is required.
#include "nfc/Protocol.h"
#include "nfc/Nci.h"

#include <algorithm>
#include <array>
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

    // CORE_INIT_RSP has an 18-byte payload with one RF interface. NCI 1.0
    // uses a fixed four-byte manufacturer-specific information field.
    const std::vector<std::uint8_t> init{
        0x40, 0x01, 0x12,
        0x00,                         // status
        0x00, 0x00, 0x00, 0x00,       // NFCC features
        0x01, 0x02,                   // one supported RF interface: ISO-DEP
        0x01,                         // maximum logical connections
        0x00, 0x00,                   // maximum routing table size
        0xFF,                         // maximum control packet payload
        0xFF, 0xFF,                   // maximum large parameter size
        0x00,                         // manufacturer ID
        0x00, 0x00, 0x00, 0x00        // fixed manufacturer-specific information
    };
    CHECK(CoreInitResponse() == init);

    const std::vector<std::uint8_t> oneCredit{0x60, 0x06, 0x03, 0x01, 0x00, 0x01};
    CHECK(ConnectionCreditsNotification(0, 1) == oneCredit);
    CHECK(ConnectionCreditsNotification(0x10, 1).empty());
}

void NciIsoDepHostSelection() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> valid{0x01, kProtocolIsoDep, kRfInterfaceIsoDep};
    CHECK(IsIsoDepPollSelection(valid));

    // The host-selected interface is explicit and must remain valid regardless
    // of which default RF interface was configured by RF_DISCOVER_MAP_CMD.
    const std::vector<std::uint8_t> frameDefault{0x01, kProtocolIsoDep, 0x01};
    CHECK(!IsIsoDepPollSelection(frameDefault));
    const std::vector<std::uint8_t> wrongId{0x02, kProtocolIsoDep, kRfInterfaceIsoDep};
    CHECK(!IsIsoDepPollSelection(wrongId));
    const std::vector<std::uint8_t> wrongProtocol{0x01, 0x01, kRfInterfaceIsoDep};
    CHECK(!IsIsoDepPollSelection(wrongProtocol));
    const std::vector<std::uint8_t> shortPayload{0x01, kProtocolIsoDep};
    CHECK(!IsIsoDepPollSelection(shortPayload));
    const std::vector<std::uint8_t> longPayload{0x01, kProtocolIsoDep, kRfInterfaceIsoDep, 0x00};
    CHECK(!IsIsoDepPollSelection(longPayload));
}

void AtrHistoricalBytes() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> atr{
        0x3B, 0x78, 0x96, 0x00, 0x00, 0x43, 0x59, 0x53, 0x48, 0x49, 0x45, 0x4C, 0x44
    };
    const std::vector<std::uint8_t> expected{0x43, 0x59, 0x53, 0x48, 0x49, 0x45, 0x4C, 0x44};
    std::vector<std::uint8_t> historical;
    CHECK(ExtractAtrHistoricalBytes(atr, historical));
    CHECK(historical == expected);

    // A valid ATR with no historical bytes must clear previous output.
    const std::vector<std::uint8_t> noHistorical{0x3B, 0x00};
    CHECK(ExtractAtrHistoricalBytes(noHistorical, historical));
    CHECK(historical.empty());
    CHECK(ExtractAtrHistoricalBytes(atr, historical));
    CHECK(historical == expected);

    // Direct convention uses the same T0/TA/TB/TC layout.
    const std::vector<std::uint8_t> directConvention{
        0x3F, 0x78, 0x96, 0x00, 0x00,
        0x43, 0x59, 0x53, 0x48, 0x49, 0x45, 0x4C, 0x44
    };
    CHECK(ExtractAtrHistoricalBytes(directConvention, historical));
    CHECK(historical == expected);
    CHECK(ExtractAtrHistoricalBytes(atr, historical));

    auto truncated = atr;
    truncated.pop_back();
    CHECK(!ExtractAtrHistoricalBytes(truncated, historical));
    CHECK(historical.empty());

    // Negative parsing tests intentionally clear the output. Restore the
    // valid ATR before using its historical bytes in the activation test.
    CHECK(ExtractAtrHistoricalBytes(atr, historical));
    CHECK(historical == expected);

    // NCI's RATS response field starts at T0 (ATS TL is omitted). Its
    // inner length counts T0, TA, TB, TC and the eight historical bytes.
    const std::vector<std::uint8_t> activated{
        0x61, 0x05, 0x21,
        0x01, 0x02, 0x04, 0x00, 0xF0, 0x01, 0x09,
        0x04, 0x00, 0x04, 0x04, 0x11, 0x22, 0x33, 0x01, 0x20,
        0x00, 0x00, 0x00, 0x0D,
        0x0C, 0x75, 0x77, 0x81, 0x02,
        0x43, 0x59, 0x53, 0x48, 0x49, 0x45, 0x4C, 0x44
    };
    const auto actual = TypeAActivatedNotification(historical);
    if (actual != activated) {
        std::cerr << "Expected activation packet (" << activated.size() << " bytes):";
        for (const auto byte : activated) std::cerr << ' ' << static_cast<unsigned>(byte);
        std::cerr << "\\nActual activation packet (" << actual.size() << " bytes):";
        for (const auto byte : actual) std::cerr << ' ' << static_cast<unsigned>(byte);
        std::cerr << '\\n';
    }
    CHECK(actual == activated);
}

void NciDiscoveryPackets() {
    using namespace WN::Nfc::Nci;
    const std::vector<std::uint8_t> discover{
        0x61, 0x03, 0x0E,
        0x01, 0x04, 0x00, 0x09, 0x04, 0x00, 0x04,
        0x04, 0x11, 0x22, 0x33, 0x01, 0x20, 0x00
    };
    CHECK(TypeADiscoveryNotification() == discover);

    auto more = discover;
    more.back() = kDiscoverNtfMore;
    CHECK(TypeADiscoveryNotification(kDiscoverNtfMore) == more);

    const std::vector<std::uint8_t> nfcDepLast{
        0x61, 0x03, 0x0E,
        0x01, 0x05, 0x00, 0x09, 0x04, 0x00, 0x04,
        0x04, 0x11, 0x22, 0x33, 0x01, 0x20, 0x00
    };
    CHECK(TypeANfcDepSentinelNotification() == nfcDepLast);

    // Mirror AOSP NativeNfcManager::handleRfDiscoveryEvent and
    // NfcTag::discoverTechnologies ordering:
    // discovery data is stored at mNumDiscNtf before the callback adjusts it;
    // NFC-DEP is excluded from the selectable-protocol count; LAST decrements once.
    const auto isoDepMore = TypeADiscoveryNotification(kDiscoverNtfMore);
    const auto sentinelLast = TypeANfcDepSentinelNotification(kDiscoverNtfLast);
    int numDiscNtf = 0;
    std::array<std::uint8_t, 2> discoveredProtocols{};
    std::size_t discoveredCount = 0;
    for (const auto* ntf : {&isoDepMore, &sentinelLast}) {
        CHECK(ntf->size() == 17);
        if (ntf->size() != 17) continue;
        CHECK(numDiscNtf >= 0 &&
              static_cast<std::size_t>(numDiscNtf) < discoveredProtocols.size());
        if (numDiscNtf >= 0 &&
            static_cast<std::size_t>(numDiscNtf) < discoveredProtocols.size()) {
            discoveredProtocols[static_cast<std::size_t>(numDiscNtf)] = (*ntf)[4];
        }
        ++discoveredCount;
        if ((*ntf)[4] != kProtocolNfcDep) ++numDiscNtf;
        if (ntf->back() != kDiscoverNtfMore) --numDiscNtf;
    }
    CHECK(discoveredCount == 2);
    CHECK(discoveredProtocols[0] == kProtocolIsoDep);
    CHECK(discoveredProtocols[1] == kProtocolNfcDep);
    CHECK(numDiscNtf == 0);

    const auto selected = std::find_if(
        discoveredProtocols.begin(), discoveredProtocols.begin() + discoveredCount,
        [](std::uint8_t protocol) { return protocol != kProtocolNfcDep; });
    CHECK(selected != discoveredProtocols.begin() + discoveredCount);
    if (selected != discoveredProtocols.begin() + discoveredCount) {
        CHECK(*selected == kProtocolIsoDep);
    }

    const std::vector<std::uint8_t> activated{
        0x61, 0x05, 0x19,
        0x01, 0x02, 0x04, 0x00, 0xF0, 0x01, 0x09,
        0x04, 0x00, 0x04, 0x04, 0x11, 0x22, 0x33, 0x01, 0x20,
        0x00, 0x00, 0x00, 0x05, 0x04, 0x75, 0x77, 0x81, 0x02
    };
    CHECK(TypeAActivatedNotification() == activated);

    const std::vector<std::uint8_t> deactivated{0x61, 0x06, 0x02, 0x00, 0x02};
    CHECK(DeactivationNotification(0x00, 0x02) == deactivated);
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

    // Enforce the same 65535-byte ceiling advertised by getConfig().
    const std::vector<std::uint8_t> maximum(kMaxReassembledApdu, 0x5A);
    packet.payload = maximum;
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Complete);
    CHECK(complete.size() == kMaxReassembledApdu);

    const std::vector<std::uint8_t> tooLarge(1, 0x00);
    packet.payload = maximum;
    packet.moreFragments = true;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::Incomplete);
    packet.payload = tooLarge;
    packet.moreFragments = false;
    CHECK(reassembler.Append(packet, complete) == ReassemblyResult::TooLarge);
    CHECK(reassembler.buffered() == 0);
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
}

}  // namespace

int main() {
    EmptyFrame();
    FragmentedHeaderAndPayload();
    MultipleFramesInOneRead();
    MaximumPayload();
    RejectInvalidFrames();
    RejectInvalidEncode();
    NciCommandParsing();
    NciInitializationPackets();
    AtrHistoricalBytes();
    NciDiscoveryPackets();
    NciIsoDepHostSelection();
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
