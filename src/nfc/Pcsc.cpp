// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "nfc/Pcsc.h"

#include <winscard.h>
#include <cwchar>
#include <utility>
#include <vector>

#pragma comment(lib, "Winscard.lib")

namespace WN::Nfc {
namespace {

constexpr DWORD kMaxResponseBytes = 65538;
constexpr std::size_t kMaxApduBytes = 0xFFFF;

std::vector<std::uint8_t> ReadAtr(SCARDHANDLE card, LONG& error, DWORD& protocol) {
    DWORD state = 0;
    wchar_t readerName[256]{};
    DWORD readerNameChars = static_cast<DWORD>(sizeof(readerName) / sizeof(readerName[0]));
    DWORD atrBytes = SCARD_ATR_LENGTH;
    std::vector<std::uint8_t> atr(SCARD_ATR_LENGTH);
    error = SCardStatusW(card, readerName, &readerNameChars, &state, &protocol, atr.data(), &atrBytes);
    if (error != SCARD_S_SUCCESS) return {};
    if (atrBytes > atr.size()) {
        error = SCARD_E_INVALID_VALUE;
        return {};
    }
    atr.resize(atrBytes);
    return atr;
}

class Context {
public:
    Context() { m_error = SCardEstablishContext(SCARD_SCOPE_USER, nullptr, nullptr, &m_handle); }
    ~Context() { if (m_handle) SCardReleaseContext(m_handle); }
    Context(const Context&) = delete;
    Context& operator=(const Context&) = delete;

    LONG error() const noexcept { return m_error; }
    SCARDCONTEXT get() const noexcept { return m_handle; }

private:
    SCARDCONTEXT m_handle = 0;
    LONG m_error = SCARD_E_NO_SERVICE;
};

}  // namespace

Connection::Connection(SCARDCONTEXT context, SCARDHANDLE card, std::wstring reader, DWORD protocol,
                       std::vector<std::uint8_t> atr)
    : m_context(context), m_card(card), m_reader(std::move(reader)), m_protocol(protocol), m_atr(std::move(atr)) {}

Connection::~Connection() {
    if (m_card) SCardDisconnect(m_card, SCARD_LEAVE_CARD);
    if (m_context) SCardReleaseContext(m_context);
}

std::unique_ptr<Connection> Connection::Open(std::wstring_view reader, LONG& error) {
    SCARDCONTEXT context = 0;
    error = SCardEstablishContext(SCARD_SCOPE_USER, nullptr, nullptr, &context);
    if (error != SCARD_S_SUCCESS) return {};

    SCARDHANDLE card = 0;
    DWORD protocol = 0;
    const std::wstring name(reader);
    error = SCardConnectW(context, name.c_str(), SCARD_SHARE_SHARED,
                          SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1, &card, &protocol);
    if (error != SCARD_S_SUCCESS) {
        SCardReleaseContext(context);
        return {};
    }

    auto atr = ReadAtr(card, error, protocol);
    if (error != SCARD_S_SUCCESS) {
        SCardDisconnect(card, SCARD_LEAVE_CARD);
        SCardReleaseContext(context);
        return {};
    }
    return std::unique_ptr<Connection>(new Connection(context, card, name, protocol, std::move(atr)));
}

TransmitResult Connection::Exchange(std::span<const std::uint8_t> apdu) {
    TransmitResult result;
    if (!m_card || apdu.size() < 4 || apdu.size() > kMaxApduBytes) {
        result.error = SCARD_E_INVALID_PARAMETER;
        return result;
    }

    const SCARD_IO_REQUEST* pci = m_protocol == SCARD_PROTOCOL_T0 ? SCARD_PCI_T0 :
                                  m_protocol == SCARD_PROTOCOL_T1 ? SCARD_PCI_T1 : nullptr;
    if (!pci) {
        result.error = SCARD_E_PROTO_MISMATCH;
        return result;
    }

    result.response.resize(kMaxResponseBytes);
    DWORD received = static_cast<DWORD>(result.response.size());
    result.error = SCardTransmit(m_card, pci, apdu.data(), static_cast<DWORD>(apdu.size()),
                                 nullptr, result.response.data(), &received);
    if (result.error == SCARD_S_SUCCESS) {
        if (received > result.response.size()) {
            result.error = SCARD_E_INVALID_VALUE;
            result.response.clear();
        } else {
            result.response.resize(received);
        }
    } else {
        result.response.clear();
    }
    return result;
}

Scan Inspect() {
    Scan result;
    Context context;
    if (context.error() != SCARD_S_SUCCESS) {
        result.error = context.error();
        return result;
    }

    DWORD chars = SCARD_AUTOALLOCATE;
    LPWSTR names = nullptr;
    const LONG listed = SCardListReadersW(context.get(), nullptr, reinterpret_cast<LPWSTR>(&names), &chars);
    if (listed == SCARD_E_NO_READERS_AVAILABLE) return result;
    if (listed != SCARD_S_SUCCESS) {
        result.error = listed;
        return result;
    }

    for (const wchar_t* name = names; *name; name += wcslen(name) + 1) {
        Reader reader;
        reader.name = name;

        SCARDHANDLE card = 0;
        DWORD activeProtocol = 0;
        reader.error = SCardConnectW(context.get(), name, SCARD_SHARE_SHARED,
                                     SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1, &card, &activeProtocol);
        if (reader.error == SCARD_S_SUCCESS) {
            reader.protocol = activeProtocol;
            DWORD state = 0;
            DWORD protocol = 0;
            wchar_t readerName[256]{};
            DWORD readerNameChars = static_cast<DWORD>(sizeof(readerName) / sizeof(readerName[0]));
            DWORD atrBytes = SCARD_ATR_LENGTH;
            reader.atr.resize(SCARD_ATR_LENGTH);
            reader.error = SCardStatusW(card, readerName, &readerNameChars, &state, &protocol,
                                        reader.atr.data(), &atrBytes);
            if (reader.error == SCARD_S_SUCCESS) {
                reader.protocol = protocol;
                reader.atr.resize(atrBytes);
            } else {
                reader.atr.clear();
            }
            SCardDisconnect(card, SCARD_LEAVE_CARD);
        }
        result.readers.push_back(std::move(reader));
    }

    SCardFreeMemory(context.get(), names);
    return result;
}

}  // namespace WN::Nfc
