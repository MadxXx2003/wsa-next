// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows PC/SC endpoint: Android NFC HAL <-> Hyper-V socket <-> PC/SC reader.
#include <winsock2.h>
#include <Windows.h>

#include "nfc/Bridge.h"
#include "nfc/Pcsc.h"
#include "nfc/Protocol.h"
#include "host/Guest.h"
#include "bluetooth/Log.h"

#include <array>
#include <memory>
#include <span>
#include <utility>
#include <vector>

namespace WN::Nfc {
namespace {

using Wire::Decoder;
using Wire::Frame;
using Wire::Type;

constexpr std::size_t kReadBufferSize = 64 * 1024;
constexpr std::uint8_t kReaderAbsent = 0;
constexpr std::uint8_t kReaderReady = 1;
constexpr std::uint8_t kReaderError = 2;

// A card-dependent reader may disappear from the PC/SC reader list when the
// card is removed. These are normal discovery transitions, not service faults.
bool IsCardAbsentError(LONG error) {
    return error == SCARD_E_NO_SMARTCARD ||
           error == SCARD_E_NO_READERS_AVAILABLE ||
           error == SCARD_E_READER_UNAVAILABLE ||
           error == SCARD_W_REMOVED_CARD;
}

bool SendAll(SOCKET socket, std::span<const std::uint8_t> bytes) {
    std::size_t sent = 0;
    while (sent < bytes.size()) {
        const int count = ::send(socket, reinterpret_cast<const char*>(bytes.data() + sent),
                                 static_cast<int>(bytes.size() - sent), 0);
        if (count <= 0) return false;
        sent += static_cast<std::size_t>(count);
    }
    return true;
}

bool SendFrame(SOCKET socket, Type type, std::span<const std::uint8_t> payload) {
    const auto bytes = Wire::Encode(type, payload);
    return SendAll(socket, bytes);
}

void AppendU32(std::vector<std::uint8_t>& out, std::uint32_t value) {
    out.push_back(static_cast<std::uint8_t>(value >> 24));
    out.push_back(static_cast<std::uint8_t>(value >> 16));
    out.push_back(static_cast<std::uint8_t>(value >> 8));
    out.push_back(static_cast<std::uint8_t>(value));
}

std::vector<std::uint8_t> ReaderState(const Connection* connection, LONG error) {
    std::vector<std::uint8_t> payload;
    payload.reserve(4 + SCARD_ATR_LENGTH);
    const bool absent = !connection && IsCardAbsentError(error);
    payload.push_back(connection ? kReaderReady : (absent ? kReaderAbsent : kReaderError));
    payload.push_back(connection && connection->protocol() == SCARD_PROTOCOL_T1 ? 2 :
                       connection && connection->protocol() == SCARD_PROTOCOL_T0 ? 1 : 0);
    const auto& atr = connection ? connection->atr() : std::vector<std::uint8_t>{};
    payload.push_back(static_cast<std::uint8_t>(atr.size() >> 8));
    payload.push_back(static_cast<std::uint8_t>(atr.size()));
    payload.insert(payload.end(), atr.begin(), atr.end());
    if (!connection && !absent && error != SCARD_S_SUCCESS) AppendU32(payload, static_cast<std::uint32_t>(error));
    return payload;
}

// Refreshing PC/SC state is deliberately separate from APDU exchange. Each Android
// ReaderState poll performs a read-only PC/SC inspection, so card insertion/removal is
// reflected in NFC discovery without sending a command APDU to the card.
void RefreshCard(std::unique_ptr<Connection>& card, LONG& error) {
    const Scan scan = Inspect();
    if (scan.error != SCARD_S_SUCCESS) {
        card.reset();
        error = scan.error;
        return;
    }

    const Reader* present = nullptr;
    for (const Reader& reader : scan.readers) {
        if (reader.error == SCARD_S_SUCCESS) {
            present = &reader;
            break;
        }
    }
    if (!present) {
        card.reset();
        error = SCARD_E_NO_SMARTCARD;
        return;
    }

    if (card && card->reader() == present->name &&
        card->protocol() == present->protocol && card->atr() == present->atr) {
        error = SCARD_S_SUCCESS;
        return;
    }

    card.reset();
    card = Connection::Open(present->name, error);
    if (!card && error == SCARD_S_SUCCESS) error = SCARD_E_NO_SMARTCARD;
    // The device can vanish between SCardListReaders and SCardConnect.
    // Normalize that race to an ordinary absent-card state.
    if (!card && IsCardAbsentError(error)) error = SCARD_E_NO_SMARTCARD;
}

void ServeSession(std::uintptr_t handle, std::stop_token stop) {
    const SOCKET socket = static_cast<SOCKET>(handle);
    Decoder decoder;
    std::array<std::uint8_t, kReadBufferSize> buffer{};
    std::unique_ptr<Connection> card;
    LONG cardError = SCARD_E_NO_SMARTCARD;
    bool greeted = false;

    auto sendState = [&] {
        const auto payload = ReaderState(card.get(), cardError);
        return SendFrame(socket, Type::ReaderState, payload);
    };

    while (!stop.stop_requested()) {
        const int count = recv(socket, reinterpret_cast<char*>(buffer.data()),
                               static_cast<int>(buffer.size()), 0);
        if (count <= 0) break;
        if (!decoder.Feed(std::span<const std::uint8_t>(buffer.data(), static_cast<std::size_t>(count)))) {
            Bt::Log("nfc: invalid or oversized bridge frame");
            break;
        }

        while (auto frame = decoder.Next()) {
            switch (frame->type) {
            case Type::Hello: {
                if (greeted || !frame->payload.empty()) {
                    Bt::Log("nfc: invalid hello frame");
                    return;
                }
                greeted = true;
                const std::array<std::uint8_t, 4> hello{'P', 'C', 'S', 'C'};
                if (!SendFrame(socket, Type::Hello, hello)) return;
                RefreshCard(card, cardError);
                if (!sendState()) return;
                break;
            }
            case Type::ReaderState:
                if (!greeted || !frame->payload.empty()) {
                    Bt::Log("nfc: unexpected reader-state request");
                    return;
                }
                RefreshCard(card, cardError);
                if (!sendState()) return;
                break;
            case Type::ApduRequest: {
                if (!greeted || frame->payload.size() < 4) {
                    Bt::Log("nfc: invalid APDU request");
                    return;
                }
                RefreshCard(card, cardError);
                TransmitResult result;
                if (card) {
                    result = card->Exchange(frame->payload);
                    if (result.error != SCARD_S_SUCCESS) {
                        cardError = result.error;
                        card.reset();
                    }
                } else {
                    result.error = cardError;
                }
                std::vector<std::uint8_t> response;
                response.reserve(4 + result.response.size());
                AppendU32(response, static_cast<std::uint32_t>(result.error));
                response.insert(response.end(), result.response.begin(), result.response.end());
                if (!SendFrame(socket, Type::ApduResponse, response)) return;
                break;
            }
            case Type::Close:
                return;
            case Type::ApduResponse:
            case Type::Error:
                Bt::Log("nfc: unexpected message type from Android");
                return;
            }
        }
        if (decoder.failed()) break;
    }
}

}  // namespace

void RunBridge(std::stop_token stop) {
    Bt::Log("nfc: PC/SC bridge starting on vsock port 0x{:08X}", kBridgePort);
    Guest::Serve(kBridgePort, "Android NFC HAL",
                 [](std::uintptr_t socket, std::stop_token sessionStop) { ServeSession(socket, sessionStop); },
                 stop);
    Bt::Log("nfc: PC/SC bridge stopped");
}

}  // namespace WN::Nfc
