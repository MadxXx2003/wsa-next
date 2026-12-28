// Windows PC/SC endpoint. Android reaches this loopback listener through adb reverse.
#include <winsock2.h>
#include <Windows.h>
#include "Pcsc.h"
#include "Pn532Serial.h"
#include "FirmwareUpdate.h"
#include "Protocol.h"
#include "Log.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <filesystem>
#include <set>
#include <sstream>
#include <thread>
#include <utility>
#include <memory>
#include <mutex>
#include <span>
#include <string>
#include <vector>
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Winscard.lib")

namespace {
using namespace WN::Nfc;
using Wire::Decoder;
using Wire::Type;

constexpr std::uint16_t kPort = 37373;
constexpr std::size_t kBuf = 64 * 1024;

// This reader/card combination loses PC/SC communication when this exact
// SELECT-by-name APDU includes a one-byte Le. The same command without Le
// succeeds, so omit Le only for this known AID SELECT; never rewrite other APDUs.
constexpr std::array<std::uint8_t, 12> kKnownSelectWithoutLe{
    0x00, 0xA4, 0x04, 0x00, 0x07, 0xD2, 0x76, 0x00, 0x00, 0x85, 0x01, 0x01
};

bool NeedsKnownSelectLeWorkaround(std::span<const std::uint8_t> apdu) {
    return apdu.size() == kKnownSelectWithoutLe.size() + 1 &&
           std::equal(kKnownSelectWithoutLe.begin(), kKnownSelectWithoutLe.end(), apdu.begin());
}

std::mutex logMutex;
std::atomic<std::uint64_t> nextSession{1};

void Log(const char* level, std::uint64_t session, const char* format, ...) {
    if (std::strcmp(level, "PCSC") == 0 && !HostLog::Enabled(HostLog::Level::Verbose)) return;
    if (std::strcmp(level, "DEBUG") == 0 && !HostLog::Enabled(HostLog::Level::Debug)) return;
    if (std::strcmp(level, "POLL") == 0 && !HostLog::Enabled(HostLog::Level::Verbose)) return;
    if (HostLog::Storage().load() == static_cast<int>(HostLog::Level::Quiet) &&
        std::strcmp(level, "ERROR") != 0 && std::strcmp(level, "SESSION") != 0) return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::lock_guard<std::mutex> lock(logMutex);
    std::fprintf(stdout, "%04u-%02u-%02u %02u:%02u:%02u.%03u [S%04llu] %s ",
        now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond, now.wMilliseconds,
        static_cast<unsigned long long>(session), level);
    va_list args;
    va_start(args, format);
    std::vfprintf(stdout, format, args);
    va_end(args);
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

const char* TypeName(Type type) {
    switch (type) {
    case Type::Hello: return "HELLO";
    case Type::ReaderState: return "READER_STATE";
    case Type::ApduRequest: return "APDU_REQUEST";
    case Type::ApduResponse: return "APDU_RESPONSE";
    case Type::Error: return "ERROR";
    case Type::Close: return "CLOSE";
    case Type::FrameRequest: return "FRAME_REQUEST";
    case Type::FrameResponse: return "FRAME_RESPONSE";
    case Type::DepActivateRequest: return "DEP_ACTIVATE_REQUEST";
    case Type::DepActivateResponse: return "DEP_ACTIVATE_RESPONSE";
    case Type::DepDataRequest: return "DEP_DATA_REQUEST";
    case Type::DepDataResponse: return "DEP_DATA_RESPONSE";
    case Type::DepReleaseRequest: return "DEP_RELEASE_REQUEST";
    case Type::DepReleaseResponse: return "DEP_RELEASE_RESPONSE";
    default: return "UNKNOWN";
    }
}
bool Absent(LONG e) {
    return e == SCARD_E_NO_SMARTCARD || e == SCARD_E_NO_READERS_AVAILABLE ||
           e == SCARD_E_READER_UNAVAILABLE || e == SCARD_W_REMOVED_CARD;
}
bool SendAll(SOCKET s, std::span<const std::uint8_t> bytes, std::uint64_t id) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const int n = send(s, reinterpret_cast<const char*>(bytes.data() + sent),
                           static_cast<int>(bytes.size() - sent), 0);
        if (n <= 0) {
            Log("ERROR", id, "socket send failed after %zu/%zu bytes: WSA=%d",
                sent, bytes.size(), WSAGetLastError());
            return false;
        }
        sent += static_cast<std::size_t>(n);
    }
    return true;
}
bool SendFrame(SOCKET s, Type type, std::span<const std::uint8_t> payload, std::uint64_t id, bool report = true) {
    const auto bytes = Wire::Encode(type, payload);
    const auto start = GetTickCount64();
    const bool ok = SendAll(s, bytes, id);
    if (report || !ok) Log(ok ? "TX" : "ERROR", id, "%s payload=%zu frame=%zu elapsed=%llums",
        TypeName(type), payload.size(), bytes.size(),
        static_cast<unsigned long long>(GetTickCount64() - start));
    return ok;
}
void U32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}
std::vector<std::uint8_t> State(const Connection* card, LONG error) {
    std::vector<std::uint8_t> payload;
    const bool absent = !card && Absent(error);
    payload.push_back(card ? 1 : absent ? 0 : 2);
    payload.push_back(card && card->protocol() == SCARD_PROTOCOL_T1 ? 2 :
                      card && card->protocol() == SCARD_PROTOCOL_T0 ? 1 : 0);
    const std::vector<std::uint8_t> empty;
    const auto& atr = card ? card->atr() : empty;
    payload.push_back(static_cast<std::uint8_t>(atr.size() >> 8));
    payload.push_back(static_cast<std::uint8_t>(atr.size()));
    payload.insert(payload.end(), atr.begin(), atr.end());
    if (!card && !absent && error != SCARD_S_SUCCESS) U32(payload, static_cast<std::uint32_t>(error));
    return payload;
}
std::vector<std::uint8_t> State(Pn532Serial& reader) {
    reader.Pump();
    const auto& targets = reader.CurrentTargets();
    const bool anyIsoDep = std::any_of(targets.begin(), targets.end(),
        [](const Pn532Serial::Target& target) {
            if (!target.present) return false;
            if (target.pollType == 0x10 || target.pollType == 0x20)
                return (target.sak & 0x20) != 0;
            // Type-B ISO-DEP is identified by the PN532's specific 0x23 poll
            // result and its retained ATQB/ATTRIB_RES record.
            return target.pollType == 0x23 && target.rawData.size() >= 14 &&
                   static_cast<std::size_t>(14 + target.rawData[13]) == target.rawData.size();
        });
    std::vector<std::uint8_t> payload{
        static_cast<std::uint8_t>(targets.empty() ? 0 : 1),
        static_cast<std::uint8_t>(anyIsoDep ? 2 : 0),
        0x00, 0x00,
        0x03,
        static_cast<std::uint8_t>(targets.size())
    };
    for (const auto& target : targets) {
        payload.push_back(target.targetNumber);
        payload.push_back(target.pollType);
        payload.push_back(static_cast<std::uint8_t>(target.rawData.size()));
        payload.insert(payload.end(), target.rawData.begin(), target.rawData.end());
    }
    return payload;
}

void Refresh(std::unique_ptr<Connection>& card, LONG& error, std::uint64_t id, const char* reason) {
    const auto start = GetTickCount64();
    Log("PCSC", id, "reader scan begin reason=%s", reason);
    auto scan = Inspect();
    Log("PCSC", id, "reader scan end elapsed=%llums error=0x%08lX readers=%zu",
        static_cast<unsigned long long>(GetTickCount64() - start),
        static_cast<unsigned long>(scan.error), scan.readers.size());
    if (scan.error != SCARD_S_SUCCESS) {
        card.reset();
        error = scan.error;
        return;
    }
    const Reader* chosen = nullptr;
    for (const auto& reader : scan.readers) {
        Log("PCSC", id, "reader name='%ls' connect/status=0x%08lX protocol=0x%08lX ATR=%zu",
            reader.name.c_str(), static_cast<unsigned long>(reader.error),
            static_cast<unsigned long>(reader.protocol), reader.atr.size());
        if (reader.error == SCARD_S_SUCCESS) { chosen = &reader; break; }
    }
    if (!chosen) {
        card.reset();
        error = SCARD_E_NO_SMARTCARD;
        Log("PCSC", id, "no usable card present");
        return;
    }
    if (card && card->reader() == chosen->name && card->protocol() == chosen->protocol &&
        card->atr() == chosen->atr) {
        error = SCARD_S_SUCCESS;
        Log("PCSC", id, "persistent card connection unchanged");
        return;
    }
    Log("PCSC", id, "opening persistent connection to '%ls'", chosen->name.c_str());
    card.reset();
    card = Connection::Open(chosen->name, error);
    Log(card ? "PCSC" : "ERROR", id, "persistent connection %s error=0x%08lX",
        card ? "opened" : "failed", static_cast<unsigned long>(error));
    if (!card && Absent(error)) error = SCARD_E_NO_SMARTCARD;
}
void Session(SOCKET socket, std::uint64_t id, Pn532Serial* pn532Reader) {
    Decoder decoder;
    std::array<std::uint8_t, kBuf> buffer{};
    std::unique_ptr<Connection> card;
    LONG error = SCARD_E_NO_SMARTCARD;
    bool greeted = false;
    std::uint64_t apduNumber = 0;
    std::uint64_t readerStateRequests = 0;
    const auto connectedAt = GetTickCount64();
    const char* endReason = "unknown";
    Log("SESSION", id, "started");
    std::vector<std::uint8_t> lastSentState;
    bool inventoryPollingLogKnown = false;
    bool lastLoggedInventoryPolling = false;
    auto sendState = [&]() {
        const auto payload = pn532Reader ? State(*pn532Reader) : State(card.get(), error);
        const bool changed = payload != lastSentState;
        if (changed) {
            if (pn532Reader) {
                const auto& targets = pn532Reader->CurrentTargets();
                Log("STATE", id, "PN532 -> Android HAL: inventory count=%zu", targets.size());
                for (const auto& target : targets) {
                    std::ostringstream uid;
                    for (std::size_t i = 0; i < target.uid.size(); ++i) {
                        if (i) uid << ':';
                        uid << std::hex << std::uppercase << static_cast<unsigned>(target.uid[i]);
                    }
                    Log("TARGET", id, "PN532 Tg=%u UID=%s ATQA=%02X%02X SAK=%02X ATS=%zu protocol=%s",
                        target.targetNumber, uid.str().c_str(), target.atqa[0], target.atqa[1],
                        target.sak, target.ats.size(), (target.sak & 0x20) ? "ISO-DEP" : "Type-A-non-ISO-DEP");
                }
            } else {
                Log("STATE", id, "PC/SC -> Android HAL: card=%s protocol=0x%02lX ATR=%zu error=0x%08lX",
                    card ? "present" : Absent(error) ? "absent" : "unknown",
                    static_cast<unsigned long>(card ? card->protocol() : 0),
                    card ? card->atr().size() : 0, static_cast<unsigned long>(error));
            }
            lastSentState = payload;
        }
        return SendFrame(socket, Type::ReaderState, payload, id, changed);
    };
    for (;;) {
        const int received = recv(socket, reinterpret_cast<char*>(buffer.data()),
                                  static_cast<int>(buffer.size()), 0);
        if (received == 0) { endReason = "peer closed socket"; break; }
        if (received == SOCKET_ERROR) {
            endReason = "recv error";
            Log("ERROR", id, "recv failed WSA=%d", WSAGetLastError());
            break;
        }
        Log("DEBUG", id, "socket bytes=%d", received);
        if (!decoder.Feed(std::span<const std::uint8_t>(buffer.data(), static_cast<std::size_t>(received)))) {
            endReason = "decoder buffer overflow";
            Log("ERROR", id, "wire decoder rejected input (buffer overflow)");
            break;
        }
        while (auto frame = decoder.Next()) {
            if (frame->type == Type::ReaderState) {
                ++readerStateRequests;
                if (readerStateRequests == 1) {
                    Log("RX", id, "Android HAL -> host: READER_STATE polling started");
                } else {
                    Log("POLL", id, "Android HAL -> host: READER_STATE request #%llu",
                        static_cast<unsigned long long>(readerStateRequests));
                }
            } else {
                Log("RX", id, "Android HAL -> host: %s payload=%zu",
                    TypeName(frame->type), frame->payload.size());
            }
            switch (frame->type) {
            case Type::Hello: {
                if (greeted || !frame->payload.empty()) {
                    endReason = "invalid HELLO";
                    Log("ERROR", id, "invalid HELLO greeted=%d payload=%zu", greeted, frame->payload.size());
                    return;
                }
                greeted = true;
                constexpr std::array<std::uint8_t, 4> helloPcsc{'P', 'C', 'S', 'C'};
                constexpr std::array<std::uint8_t, 4> helloPn532{'P', 'N', '3', '2'};
                const auto& hello = pn532Reader ? helloPn532 : helloPcsc;
                if (!SendFrame(socket, Type::Hello, hello, id)) { endReason = "HELLO response send failed"; return; }
                if (pn532Reader) { pn532Reader->Pump(); Log("SERIAL", id, "PN532 serial backend connected"); }
                else Refresh(card, error, id, "HELLO");
                if (!sendState()) { endReason = "initial reader state send failed"; return; }
                break;
            }
            case Type::ReaderState: {
                if (!greeted || frame->payload.size() < 4 ||
                    frame->payload[0] > 1 || frame->payload[1] > 15 ||
                    frame->payload.size() != 4 + static_cast<std::size_t>(frame->payload[1]) * 2) {
                    endReason = "invalid READER_STATE poll profile";
                    Log("ERROR", id, "invalid READER_STATE profile greeted=%d payload=%zu backend=%s",
                        greeted, frame->payload.size(), pn532Reader ? "PN532" : "PCSC");
                    return;
                }
                const bool enableInventory = frame->payload[0] != 0;
                const std::uint16_t totalDurationMs =
                    static_cast<std::uint16_t>(frame->payload[2]) |
                    static_cast<std::uint16_t>(frame->payload[3] << 8);
                if (totalDurationMs == 0) {
                    endReason = "invalid zero NCI TOTAL_DURATION";
                    Log("ERROR", id, "invalid READER_STATE TOTAL_DURATION=0");
                    return;
                }
                std::vector<std::pair<std::uint8_t, std::uint8_t>> pollProfile;
                pollProfile.reserve(frame->payload[1]);
                for (std::size_t i = 0; i < frame->payload[1]; ++i) {
                    pollProfile.emplace_back(frame->payload[4 + i * 2],
                                              frame->payload[5 + i * 2]);
                }
                if (pn532Reader) {
                    if (!pn532Reader->SetPolling(enableInventory, pollProfile, totalDurationMs)) {
                        endReason = "PN532 poll-control transaction failed";
                        Log("ERROR", id, "PN532 poll-control failed: requested=%u profile=%zu totalDuration=%u ms",
                            enableInventory ? 1u : 0u, pollProfile.size(), totalDurationMs);
                        return;
                    }
                    // Android polls READER_STATE periodically. SetPolling is
                    // idempotent, so only log actual enable/disable transitions.
                    if (!inventoryPollingLogKnown ||
                        lastLoggedInventoryPolling != enableInventory) {
                        Log("RF", id, "PN532 inventory polling %s",
                            enableInventory ? "enabled (discovery)" : "paused (target session/batch)");
                        lastLoggedInventoryPolling = enableInventory;
                        inventoryPollingLogKnown = true;
                    }
                    pn532Reader->Pump();
                } else {
                    Refresh(card, error, id, "reader-state request");
                }
                if (!sendState()) { endReason = "reader state send failed"; return; }
                break;
            }
            case Type::ApduRequest: {
                if (!greeted || (pn532Reader
                        ? (frame->payload.empty() ||
                           (frame->payload.size() > 1 && frame->payload.size() < 5))
                        : frame->payload.size() < 4)) {
                    endReason = "invalid APDU request";
                    Log("ERROR", id, "invalid APDU request greeted=%d bytes=%zu", greeted, frame->payload.size());
                    return;
                }
                const auto number = ++apduNumber;
                Log("APDU", id, "#%llu begin command=%zu bytes (contents redacted)",
                    static_cast<unsigned long long>(number), frame->payload.size());
                if (number == 1) {
                    std::string commandHex;
                    commandHex.reserve(frame->payload.size() * 3);
                    char byteHex[3]{};
                    for (std::size_t i = 0; i < frame->payload.size(); ++i) {
                        if (i != 0) commandHex.push_back(' ');
                        std::snprintf(byteHex, sizeof(byteHex), "%02X",
                                      static_cast<unsigned>(frame->payload[i]));
                        commandHex += byteHex;
                    }
                    Log("APDU", id, "#%llu first command hex: %s",
                        static_cast<unsigned long long>(number), commandHex.c_str());
                }
                if (pn532Reader) pn532Reader->Pump();
                else Refresh(card, error, id, "before APDU");
                TransmitResult result;
                const auto transmitStart = GetTickCount64();
                if (pn532Reader) {
                    if (frame->payload.size() >= 1) {
                        const std::uint8_t targetNumber = frame->payload[0];
                        const auto* target = pn532Reader->FindTarget(targetNumber);
                        const bool isoDepTarget = target &&
                            (((target->pollType == 0x10 || target->pollType == 0x20) &&
                              (target->sak & 0x20) != 0) ||
                             ((target->pollType == 0x03 || target->pollType == 0x23) &&
                              target->rawData.size() >= 14 &&
                              static_cast<std::size_t>(14 + target->rawData[13]) ==
                                  target->rawData.size()));
                        if (isoDepTarget) {
                            std::vector<std::uint8_t> pn532Command(frame->payload.begin() + 1, frame->payload.end());
                            if (NeedsKnownSelectLeWorkaround(pn532Command)) {
                                pn532Command.pop_back();
                                Log("APDU", id, "#%llu applied known SELECT compatibility workaround to Tg=%u",
                                    static_cast<unsigned long long>(number), targetNumber);
                            }
                            const bool ok = pn532Reader->Exchange(targetNumber, pn532Command, result.response);
                            result.error = ok ? SCARD_S_SUCCESS : SCARD_E_NOT_TRANSACTED;
                            Log(ok ? "APDU" : "ERROR", id,
                                "#%llu PN532 InDataExchange Tg=%u %s command=%zu response=%zu bytes",
                                static_cast<unsigned long long>(number), targetNumber,
                                ok ? "completed" : "failed", pn532Command.size(), result.response.size());
                        } else {
                            result.error = SCARD_E_NO_SMARTCARD;
                            Log("ERROR", id, "#%llu APDU target Tg=%u is absent or not ISO-DEP",
                                static_cast<unsigned long long>(number), targetNumber);
                        }
                    } else {
                        result.error = SCARD_E_INVALID_PARAMETER;
                        Log("ERROR", id, "#%llu malformed PN532 APDU request: missing Tg prefix",
                            static_cast<unsigned long long>(number));
                    }
                } else if (card) {
                    std::vector<std::uint8_t> rewrittenCommand;
                    std::span<const std::uint8_t> command = frame->payload;
                    if (NeedsKnownSelectLeWorkaround(command)) {
                        rewrittenCommand.assign(command.begin(), command.end() - 1);
                        command = rewrittenCommand;
                        Log("APDU", id,
                            "#%llu applied known SELECT compatibility workaround: omitted trailing Le (13 -> 12 bytes)",
                            static_cast<unsigned long long>(number));
                    }
                    Log("APDU", id, "#%llu calling SCardTransmit protocol=0x%08lX command=%zu bytes",
                        static_cast<unsigned long long>(number), static_cast<unsigned long>(card->protocol()),
                        command.size());
                    result = card->Exchange(command);
                    Log(result.error == SCARD_S_SUCCESS ? "APDU" : "ERROR", id,
                        "#%llu SCardTransmit finished elapsed=%llums status=0x%08lX response=%zu bytes",
                        static_cast<unsigned long long>(number),
                        static_cast<unsigned long long>(GetTickCount64() - transmitStart),
                        static_cast<unsigned long>(result.error), result.response.size());
                    if (result.error != SCARD_S_SUCCESS) {
                        error = result.error;
                        card.reset();
                    }
                } else {
                    result.error = error;
                    Log("ERROR", id, "#%llu no active card connection status=0x%08lX",
                        static_cast<unsigned long long>(number), static_cast<unsigned long>(error));
                }
                std::vector<std::uint8_t> payload;
                U32(payload, static_cast<std::uint32_t>(result.error));
                payload.insert(payload.end(), result.response.begin(), result.response.end());
                if (!SendFrame(socket, Type::ApduResponse, payload, id)) {
                    endReason = "APDU response send failed";
                    Log("ERROR", id, "#%llu response could not be delivered", static_cast<unsigned long long>(number));
                    return;
                }
                Log("APDU", id, "#%llu complete total=%llums status=0x%08lX",
                    static_cast<unsigned long long>(number),
                    static_cast<unsigned long long>(GetTickCount64() - transmitStart),
                    static_cast<unsigned long>(result.error));
                break;
            }
            case Type::FrameRequest: {
                if (!greeted) {
                    endReason = "Frame request received before HELLO";
                    return;
                }
                if (!pn532Reader || frame->payload.size() < 2 ||
                    frame->payload.size() > 63) {
                    Log("ERROR", id, "Frame request rejected: backend=%s payload=%zu",
                        pn532Reader ? "PN532" : "PCSC", frame->payload.size());
                    std::vector<std::uint8_t> response;
                    U32(response, static_cast<std::uint32_t>(SCARD_E_NOT_TRANSACTED));
                    if (!SendFrame(socket, Type::FrameResponse, response, id)) {
                        endReason = "Frame error response send failed";
                        return;
                    }
                    break;
                }
                const std::uint8_t targetNumber = frame->payload[0];
                std::vector<std::uint8_t> rfFrame(frame->payload.begin() + 1,
                                                  frame->payload.end());
                std::vector<std::uint8_t> rfResponse;
                const bool ok = pn532Reader->ExchangeFrame(targetNumber, rfFrame, rfResponse);
                std::vector<std::uint8_t> response;
                U32(response, static_cast<std::uint32_t>(ok ? SCARD_S_SUCCESS : SCARD_E_NOT_TRANSACTED));
                if (ok) response.insert(response.end(), rfResponse.begin(), rfResponse.end());
                if (!SendFrame(socket, Type::FrameResponse, response, id)) {
                    endReason = "Frame response send failed";
                    return;
                }
                Log(ok ? "RF" : "ERROR", id,
                    "PN532 raw Frame exchange Tg=%u tx=%zu rx=%zu success=%u",
                    targetNumber, rfFrame.size(), rfResponse.size(), ok ? 1u : 0u);
                break;
            }
            case Type::DepActivateRequest: {
                if (!greeted || !pn532Reader || frame->payload.size() < 4) {
                    std::vector<std::uint8_t> response;
                    U32(response, static_cast<std::uint32_t>(SCARD_E_NOT_TRANSACTED));
                    response.insert(response.end(), {0x00, 0x00});
                    if (!SendFrame(socket, Type::DepActivateResponse, response, id)) {
                        endReason = "DEP activation error response send failed";
                        return;
                    }
                    break;
                }
                const std::uint8_t targetNumber = frame->payload[0];
                const std::uint8_t pollType = frame->payload[1];
                const std::size_t uidLength = frame->payload[2];
                std::size_t offset = 3;
                if (uidLength > 10 || offset + uidLength + 1 > frame->payload.size()) {
                    endReason = "malformed DEP activation request";
                    return;
                }
                std::vector<std::uint8_t> uid(
                    frame->payload.begin() + static_cast<std::ptrdiff_t>(offset),
                    frame->payload.begin() + static_cast<std::ptrdiff_t>(offset + uidLength));
                offset += uidLength;
                const std::size_t generalLength = frame->payload[offset++];
                if (generalLength > 48 || offset + generalLength != frame->payload.size()) {
                    endReason = "malformed DEP activation general bytes";
                    return;
                }
                std::vector<std::uint8_t> generalBytes(
                    frame->payload.begin() + static_cast<std::ptrdiff_t>(offset),
                    frame->payload.end());
                std::vector<std::uint8_t> atrResponse;
                const bool ok = pn532Reader->ActivateNfcDep(
                    targetNumber, pollType, uid, generalBytes, atrResponse);
                std::vector<std::uint8_t> response;
                U32(response, static_cast<std::uint32_t>(
                    ok ? SCARD_S_SUCCESS : SCARD_E_NOT_TRANSACTED));
                response.push_back(static_cast<std::uint8_t>(atrResponse.size() >> 8));
                response.push_back(static_cast<std::uint8_t>(atrResponse.size()));
                if (ok) response.insert(response.end(), atrResponse.begin(), atrResponse.end());
                if (!SendFrame(socket, Type::DepActivateResponse, response, id)) {
                    endReason = "DEP activation response send failed";
                    return;
                }
                Log(ok ? "RF" : "ERROR", id,
                    "PN532 NFC-DEP activation Tg=%u pollType=0x%02X UID=%zu Gi=%zu ATR_RES=%zu success=%u",
                    targetNumber, pollType, uid.size(), generalBytes.size(),
                    atrResponse.size(), ok ? 1u : 0u);
                break;
            }
            case Type::DepDataRequest: {
                if (!greeted || !pn532Reader || frame->payload.size() < 2 ||
                    frame->payload.size() > 253 || frame->payload[0] != 1) {
                    std::vector<std::uint8_t> response;
                    U32(response, static_cast<std::uint32_t>(SCARD_E_NOT_TRANSACTED));
                    response.insert(response.end(), {0x00, 0x00});
                    if (!SendFrame(socket, Type::DepDataResponse, response, id)) {
                        endReason = "DEP data error response send failed";
                        return;
                    }
                    break;
                }
                std::vector<std::uint8_t> data(
                    frame->payload.begin() + 1, frame->payload.end());
                std::vector<std::uint8_t> depResponse;
                const bool ok = pn532Reader->ExchangeNfcDep(data, depResponse);
                std::vector<std::uint8_t> response;
                U32(response, static_cast<std::uint32_t>(
                    ok ? SCARD_S_SUCCESS : SCARD_E_NOT_TRANSACTED));
                response.push_back(static_cast<std::uint8_t>(depResponse.size() >> 8));
                response.push_back(static_cast<std::uint8_t>(depResponse.size()));
                if (ok) response.insert(response.end(), depResponse.begin(), depResponse.end());
                if (!SendFrame(socket, Type::DepDataResponse, response, id)) {
                    endReason = "DEP data response send failed";
                    return;
                }
                Log(ok ? "RF" : "ERROR", id,
                    "PN532 NFC-DEP data exchange tx=%zu rx=%zu success=%u",
                    data.size(), depResponse.size(), ok ? 1u : 0u);
                break;
            }
            case Type::DepReleaseRequest: {
                const bool valid = frame->payload.size() == 2 &&
                    frame->payload[0] <= 2 && frame->payload[1] <= 4 &&
                    (frame->payload[0] != 0 || frame->payload[1] == 0);
                uint8_t failure = 0;
                const bool available = greeted && pn532Reader;
                const bool ok = available && valid &&
                    pn532Reader->ControlTarget(frame->payload[0], frame->payload[1], &failure);
                if (!valid) failure = 1;
                else if (!available) failure = 6;
                const char* reason = ok ? "OK" :
                    (failure & 0x80u) ? "STATUS" :
                    failure == 1 ? "ARG" :
                    failure == 2 ? "ACK" :
                    failure == 3 ? "TIME" :
                    failure == 4 ? "FRAME" :
                    failure == 5 ? "STATUS" :
                    failure == 6 ? "LINK" : "UNKNOWN";
                std::vector<std::uint8_t> response;
                U32(response, static_cast<std::uint32_t>(
                    ok ? SCARD_S_SUCCESS : SCARD_E_NOT_TRANSACTED));
                if (!SendFrame(socket, Type::DepReleaseResponse, response, id)) {
                    endReason = "target deactivation response send failed";
                    return;
                }
                Log(ok ? "RF" : "ERROR", id,
                    "PN532 target control Tg=%u operation=%u %s failure=0x%02X",
                    valid ? frame->payload[0] : 0u,
                    valid ? frame->payload[1] : 0u, reason, failure);
                break;
            }
            case Type::Close:
                endReason = "peer requested CLOSE";
                Log("SESSION", id, "peer requested CLOSE");
                return;
            default:
                endReason = "unexpected frame type";
                Log("ERROR", id, "unexpected frame type=%u", static_cast<unsigned>(frame->type));
                return;
            }
        }
        if (decoder.failed()) {
            endReason = "malformed wire frame";
            Log("ERROR", id, "wire decoder rejected malformed frame");
            break;
        }
    }
    Log("SESSION", id, "ended reason=%s lifetime=%llums APDUs=%llu",
        endReason, static_cast<unsigned long long>(GetTickCount64() - connectedAt),
        static_cast<unsigned long long>(apduNumber));
}
std::atomic<SOCKET> listener{INVALID_SOCKET};
BOOL WINAPI Handler(DWORD type) {
    if (type == CTRL_C_EVENT || type == CTRL_BREAK_EVENT ||
        type == CTRL_CLOSE_EVENT || type == CTRL_SHUTDOWN_EVENT) {
        const SOCKET socket = listener.exchange(INVALID_SOCKET);
        if (socket != INVALID_SOCKET) { shutdown(socket, SD_BOTH); closesocket(socket); }
        return TRUE;
    }
    return FALSE;
}

std::atomic_bool stopAdbSupervisor{false};

std::string QuoteWindowsArg(const std::string& value) {
    std::string out = "\"";
    std::size_t slashes = 0;
    for (char ch : value) {
        if (ch == '\\') { ++slashes; continue; }
        if (ch == '\"') {
            out.append(slashes * 2 + 1, '\\');
            out.push_back('\"');
            slashes = 0;
            continue;
        }
        out.append(slashes, '\\');
        slashes = 0;
        out.push_back(ch);
    }
    out.append(slashes * 2, '\\');
    out.push_back('\"');
    return out;
}

bool RunHiddenProcess(const std::vector<std::string>& arguments,
                      std::string& output, DWORD timeoutMs = 12000) {
    output.clear();
    if (arguments.empty()) return false;
    SECURITY_ATTRIBUTES security{sizeof(SECURITY_ATTRIBUTES), nullptr, TRUE};
    HANDLE readPipe = nullptr, writePipe = nullptr;
    if (!CreatePipe(&readPipe, &writePipe, &security, 0)) return false;
    SetHandleInformation(readPipe, HANDLE_FLAG_INHERIT, 0);

    std::string command;
    for (const auto& arg : arguments) {
        if (!command.empty()) command.push_back(' ');
        command += QuoteWindowsArg(arg);
    }
    STARTUPINFOA startup{};
    startup.cb = sizeof(startup);
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdOutput = writePipe;
    startup.hStdError = writePipe;
    startup.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION process{};
    const BOOL created = CreateProcessA(nullptr, command.data(), nullptr, nullptr, TRUE,
        CREATE_NO_WINDOW, nullptr, nullptr, &startup, &process);
    CloseHandle(writePipe);
    if (!created) {
        CloseHandle(readPipe);
        return false;
    }

    const DWORD wait = WaitForSingleObject(process.hProcess, timeoutMs);
    if (wait == WAIT_TIMEOUT) {
        TerminateProcess(process.hProcess, 124);
        WaitForSingleObject(process.hProcess, 1000);
    }
    // Drain only bytes already written. Some adb server versions inherit the
    // child's pipe handle, so waiting for EOF can otherwise hang the manager.
    char buffer[2048];
    DWORD count = 0;
    DWORD available = 0;
    while (PeekNamedPipe(readPipe, nullptr, 0, nullptr, &available, nullptr) && available != 0) {
        const DWORD request = (std::min)(available, static_cast<DWORD>(sizeof(buffer)));
        if (!ReadFile(readPipe, buffer, request, &count, nullptr) || count == 0) break;
        output.append(buffer, count);
        if (output.size() > 64 * 1024) break;
        available = 0;
    }
    DWORD exitCode = 1;
    GetExitCodeProcess(process.hProcess, &exitCode);
    CloseHandle(readPipe);
    CloseHandle(process.hThread);
    CloseHandle(process.hProcess);
    return wait == WAIT_OBJECT_0 && exitCode == 0;
}

std::string ResolveAdbPath(const std::string& requested) {
    if (!requested.empty()) return requested;
    char modulePath[MAX_PATH]{};
    const DWORD length = GetModuleFileNameA(nullptr, modulePath, MAX_PATH);
    if (length > 0 && length < MAX_PATH) {
        const auto directory = std::filesystem::path(modulePath).parent_path();
        const auto beside = directory / "adb.exe";
        if (std::filesystem::exists(beside)) return beside.string();
        const auto platformTools = directory / "platform-tools" / "adb.exe";
        if (std::filesystem::exists(platformTools)) return platformTools.string();
    }
    return "adb.exe";
}

bool ListAdbDevices(const std::string& adb, std::vector<std::string>& online) {
    std::string output;
    if (!RunHiddenProcess({adb, "devices"}, output)) return false;
    online.clear();
    std::istringstream lines(output);
    std::string line;
    while (std::getline(lines, line)) {
        std::istringstream fields(line);
        std::string serial, state;
        if (!(fields >> serial >> state) || serial == "List") continue;
        if (state == "device") online.push_back(serial);
        else Log("ADB", 0, "device %s is %s; waiting for authorized online state",
                 serial.c_str(), state.c_str());
    }
    return true;
}

void AdbSupervisor(std::string requestedAdb, std::string requestedSerial) {
    const std::string adb = ResolveAdbPath(requestedAdb);
    Log("ADB", 0, "ADB supervisor starting; executable=%s", adb.c_str());
    std::string output;
    if (!RunHiddenProcess({adb, "start-server"}, output)) {
        Log("ADB", 0, "ADB server start returned non-zero (it may already be running): %s",
            output.c_str());
    }

    std::set<std::string> rootAttempted;
    std::string activeSerial;
    std::string disconnectedSerial;
    ULONGLONG disconnectedAt = 0;
    bool frameworkInitialized = false;
    bool reverseInstalled = false;
    ULONGLONG lastStatusLog = 0;

    while (!stopAdbSupervisor.load()) {
        std::vector<std::string> online;
        if (!ListAdbDevices(adb, online)) {
            Log("ADB", 0, "could not query ADB devices; retrying");
            Sleep(2000);
            continue;
        }
        std::string serial;
        if (!requestedSerial.empty()) {
            if (std::find(online.begin(), online.end(), requestedSerial) != online.end())
                serial = requestedSerial;
        } else if (!online.empty()) {
            serial = online.front();
            if (online.size() > 1)
                Log("ADB", 0, "multiple ADB devices online; selecting first (%s); use --serial to choose",
                    serial.c_str());
        }

        if (serial.empty()) {
            if (!activeSerial.empty()) {
                Log("ADB", 0, "ADB device disconnected; waiting for USB/ADB reconnect");
                disconnectedSerial = activeSerial;
                disconnectedAt = GetTickCount64();
            } else if (!disconnectedSerial.empty() &&
                       GetTickCount64() - disconnectedAt >= 6000) {
                // A real tablet reboot is longer than the short adbd restart
                // caused by "adb root". Re-attempt root on the next boot/connect.
                rootAttempted.erase(disconnectedSerial);
                disconnectedSerial.clear();
            }
            activeSerial.clear();
            frameworkInitialized = false;
            reverseInstalled = false;
            Sleep(1500);
            continue;
        }

        if (serial != activeSerial) {
            activeSerial = serial;
            disconnectedSerial.clear();
            frameworkInitialized = false;
            reverseInstalled = false;
            Log("ADB", 0, "ADB device online: %s", serial.c_str());
            if (rootAttempted.insert(serial).second) {
                output.clear();
                const bool rootOk = RunHiddenProcess({adb, "-s", serial, "root"}, output, 8000);
                Log("ADB", 0, "adb root attempt %s: %s",
                    rootOk ? "accepted" : "not available (continuing without root)",
                    output.empty() ? "(no output)" : output.c_str());
                Sleep(1800); // adbd may restart after accepting root.
                continue;
            }
        }

        output.clear();
        if (RunHiddenProcess({adb, "-s", serial, "reverse",
                              "localabstract:nfc-pcsc", "tcp:37373"}, output)) {
            if (!reverseInstalled)
                Log("ADB", 0, "ADB reverse installed: localabstract:nfc-pcsc -> tcp:37373");
            reverseInstalled = true;
        } else {
            reverseInstalled = false;
            Log("ADB", 0, "ADB reverse failed; will retry: %s",
                output.empty() ? "no diagnostic output" : output.c_str());
        }

        if (!frameworkInitialized) {
            output.clear();
            if (RunHiddenProcess({adb, "-s", serial, "shell", "getprop", "sys.boot_completed"}, output) &&
                output.find('1') != std::string::npos) {
                std::string enableOutput, pidOutput, broadcastOutput;
                const bool enabled = RunHiddenProcess(
                    {adb, "-s", serial, "shell", "pm", "enable", "--user", "0", "com.android.nfc"},
                    enableOutput);
                const bool alreadyRunning = RunHiddenProcess(
                    {adb, "-s", serial, "shell", "pidof", "com.android.nfc"}, pidOutput) &&
                    !pidOutput.empty();
                const bool broadcast = alreadyRunning || RunHiddenProcess(
                    {adb, "-s", serial, "shell", "am", "broadcast", "--user", "0",
                     "-a", "android.intent.action.BOOT_COMPLETED", "-p", "com.android.nfc"},
                    broadcastOutput);
                Log("ADB", 0, "NFC framework boot recovery: package-enable=%s process=%s boot-broadcast=%s",
                    enabled ? "ok" : "failed", alreadyRunning ? "already-running" : "not-running",
                    broadcast ? (alreadyRunning ? "not-needed" : "sent") : "failed");
                frameworkInitialized = enabled && broadcast;
            }
        }

        const ULONGLONG now = GetTickCount64();
        if (now - lastStatusLog >= 15000) {
            Log("ADB", 0, "supervisor active for device %s; reverse=%s framework-init=%s",
                serial.c_str(), reverseInstalled ? "ready" : "pending",
                frameworkInitialized ? "done" : "pending");
            lastStatusLog = now;
        }
        Sleep(2000);
    }
    Log("ADB", 0, "ADB supervisor stopped");
}
} // namespace

int main(int argc, char** argv) {
    HostLog::Initialize(argc, argv);
    std::string adbPath;
    std::string adbSerial;
    std::string pn532Port;
    std::string updatePort, updateFile;
    for (int i = 1; i < argc; ++i) {
        if (std::strcmp(argv[i], "--adb") == 0 && i + 1 < argc) adbPath = argv[++i];
        else if (std::strncmp(argv[i], "--adb=", 6) == 0) adbPath = argv[i] + 6;
        else if (std::strcmp(argv[i], "--serial") == 0 && i + 1 < argc) adbSerial = argv[++i];
        else if (std::strncmp(argv[i], "--serial=", 9) == 0) adbSerial = argv[i] + 9;
        else if (std::strcmp(argv[i], "--update") == 0 && i + 2 < argc) { updatePort = argv[++i]; updateFile = argv[++i]; }
        else if (std::strcmp(argv[i], "--pn532") == 0 && i + 1 < argc) pn532Port = argv[++i];
        else if (std::strncmp(argv[i], "--pn532=", 8) == 0) pn532Port = argv[i] + 8;
    }
    if (!updatePort.empty()) return RunFirmwareUpdate(updatePort, updateFile);
    Pn532Serial pn532Reader;
    Pn532Serial* activePn532 = nullptr;
    if (!pn532Port.empty()) {
        std::string serialError;
        if (!pn532Reader.Open(pn532Port, serialError)) {
            std::fprintf(stderr, "PN532 serial open failed (%s): %s\\n", pn532Port.c_str(), serialError.c_str());
            return 2;
        }
        activePn532 = &pn532Reader;
        std::fprintf(stdout, "PN532 serial backend ready on %s\\n", pn532Port.c_str());
    }
    std::thread adbThread;
    WSADATA data{};
    if (WSAStartup(MAKEWORD(2, 2), &data)) {
        std::fprintf(stderr, "WSAStartup failed\n");
        return 1;
    }
    SOCKET server = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (server == INVALID_SOCKET) {
        std::fprintf(stderr, "socket: %d\n", WSAGetLastError());
        WSACleanup();
        return 1;
    }
    sockaddr_in address{};
    address.sin_family = AF_INET;
    address.sin_port = htons(kPort);
    address.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(server, reinterpret_cast<sockaddr*>(&address), sizeof(address)) ||
        listen(server, 4)) {
        std::fprintf(stderr, "bind/listen 127.0.0.1:%u: %d\n", kPort, WSAGetLastError());
        closesocket(server);
        WSACleanup();
        return 1;
    }
    listener = server;
    SetConsoleCtrlHandler(Handler, TRUE);
    adbThread = std::thread(AdbSupervisor, adbPath, adbSerial);
    Log("INFO", 0, "%s bridge listening on 127.0.0.1:%u log-level=%s", activePn532 ? "PN532" : "PC/SC", kPort, HostLog::Name());
    Log("INFO", 0, "ADB command: adb reverse localabstract:nfc-pcsc tcp:%u", kPort);
    while (listener.load() != INVALID_SOCKET) {
        SOCKET client = accept(server, nullptr, nullptr);
        if (client == INVALID_SOCKET) {
            if (listener.load() != INVALID_SOCKET)
                Log("ERROR", 0, "accept failed WSA=%d", WSAGetLastError());
            break;
        }
        const auto id = nextSession.fetch_add(1);
        Log("SESSION", id, "Android HAL connected");
        Session(client, id, activePn532);
        shutdown(client, SD_BOTH);
        closesocket(client);
        Log("SESSION", id, "Android HAL disconnected");
    }
    listener = INVALID_SOCKET;
    closesocket(server);
    WSACleanup();
    if (activePn532) pn532Reader.Close();
    stopAdbSupervisor = true;
    if (adbThread.joinable()) adbThread.join();
    Log("INFO", 0, "bridge stopped");
    return 0;
}
