// WSA-Next © 2026 Marek Wesołowski - wesmar
#include "Pcsc.h"
#include "Log.h"

#include <winscard.h>
#include <cwchar>
#include <chrono>
#include <cstdio>
#include <utility>
#include <vector>

#pragma comment(lib, "Winscard.lib")

namespace WN::Nfc {
namespace {

constexpr DWORD kMaxResponseBytes = 65538;
constexpr std::size_t kMaxApduBytes = 0xFFFF;

using Clock = std::chrono::steady_clock;
unsigned long long ElapsedMs(Clock::time_point start) {
    return static_cast<unsigned long long>(
        std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count());
}
void PcscLog(const char* operation, LONG status, unsigned long long elapsed,
             std::size_t responseBytes = 0) {
    const bool expectedAbsence =
        status == SCARD_E_NO_SMARTCARD || status == SCARD_E_NO_READERS_AVAILABLE ||
        status == SCARD_E_READER_UNAVAILABLE || status == SCARD_W_REMOVED_CARD;
    if (!HostLog::Enabled(HostLog::Level::Verbose) &&
        (status == SCARD_S_SUCCESS || expectedAbsence)) return;
    SYSTEMTIME now{};
    GetLocalTime(&now);
    std::fprintf(stdout, "%04u-%02u-%02u %02u:%02u:%02u.%03u [PCSC] %s status=0x%08lX elapsed=%llums response=%zu bytes\n",
                 now.wYear, now.wMonth, now.wDay, now.wHour, now.wMinute, now.wSecond,
                 now.wMilliseconds, operation, static_cast<unsigned long>(status), elapsed, responseBytes);
    std::fflush(stdout);
}

std::vector<std::uint8_t> ReadAtr(SCARDHANDLE card, LONG& error, DWORD& protocol) {
    const auto start = Clock::now();
    DWORD state = 0;
    wchar_t readerName[256]{};
    DWORD readerNameChars = static_cast<DWORD>(sizeof(readerName) / sizeof(readerName[0]));
    DWORD atrBytes = SCARD_ATR_LENGTH;
    std::vector<std::uint8_t> atr(SCARD_ATR_LENGTH);
    error = SCardStatusW(card, readerName, &readerNameChars, &state, &protocol, atr.data(), &atrBytes);
    PcscLog("SCardStatusW", error, ElapsedMs(start), error == SCARD_S_SUCCESS ? atrBytes : 0);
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
    Context() {
        const auto start = Clock::now();
        m_error = SCardEstablishContext(SCARD_SCOPE_USER, nullptr, nullptr, &m_handle);
        PcscLog("SCardEstablishContext", m_error, ElapsedMs(start));
    }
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
    if (m_card) {
        const auto start = Clock::now();
        const LONG status = SCardDisconnect(m_card, SCARD_LEAVE_CARD);
        PcscLog("SCardDisconnect", status, ElapsedMs(start));
    }
    if (m_context) {
        const auto start = Clock::now();
        const LONG status = SCardReleaseContext(m_context);
        PcscLog("SCardReleaseContext", status, ElapsedMs(start));
    }
}

std::unique_ptr<Connection> Connection::Open(std::wstring_view reader, LONG& error) {
    SCARDCONTEXT context = 0;
    auto start = Clock::now();
    error = SCardEstablishContext(SCARD_SCOPE_USER, nullptr, nullptr, &context);
    PcscLog("SCardEstablishContext(connection)", error, ElapsedMs(start));
    if (error != SCARD_S_SUCCESS) return {};

    SCARDHANDLE card = 0;
    DWORD protocol = 0;
    const std::wstring name(reader);
    start = Clock::now();
    error = SCardConnectW(context, name.c_str(), SCARD_SHARE_SHARED,
                          SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1, &card, &protocol);
    PcscLog("SCardConnectW", error, ElapsedMs(start));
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
        PcscLog("SCardTransmit validation", result.error, 0);
        return result;
    }

    const SCARD_IO_REQUEST* pci = m_protocol == SCARD_PROTOCOL_T0 ? SCARD_PCI_T0 :
                                  m_protocol == SCARD_PROTOCOL_T1 ? SCARD_PCI_T1 : nullptr;
    if (!pci) {
        result.error = SCARD_E_PROTO_MISMATCH;
        PcscLog("SCardTransmit protocol validation", result.error, 0);
        return result;
    }

    result.response.resize(kMaxResponseBytes);
    DWORD received = static_cast<DWORD>(result.response.size());
    const auto start = Clock::now();
    result.error = SCardTransmit(m_card, pci, apdu.data(), static_cast<DWORD>(apdu.size()),
                                 nullptr, result.response.data(), &received);
    PcscLog("SCardTransmit", result.error, ElapsedMs(start),
            result.error == SCARD_S_SUCCESS ? received : 0);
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
    const auto listStart = Clock::now();
    const LONG listed = SCardListReadersW(context.get(), nullptr, reinterpret_cast<LPWSTR>(&names), &chars);
    PcscLog("SCardListReadersW", listed, ElapsedMs(listStart));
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
        auto start = Clock::now();
        reader.error = SCardConnectW(context.get(), name, SCARD_SHARE_SHARED,
                                     SCARD_PROTOCOL_T0 | SCARD_PROTOCOL_T1, &card, &activeProtocol);
        PcscLog("SCardConnectW(scan)", reader.error, ElapsedMs(start));
        if (reader.error == SCARD_S_SUCCESS) {
            reader.protocol = activeProtocol;
            DWORD state = 0;
            DWORD protocol = 0;
            wchar_t readerName[256]{};
            DWORD readerNameChars = static_cast<DWORD>(sizeof(readerName) / sizeof(readerName[0]));
            DWORD atrBytes = SCARD_ATR_LENGTH;
            reader.atr.resize(SCARD_ATR_LENGTH);
            start = Clock::now();
            reader.error = SCardStatusW(card, readerName, &readerNameChars, &state, &protocol,
                                        reader.atr.data(), &atrBytes);
            PcscLog("SCardStatusW(scan)", reader.error, ElapsedMs(start),
                    reader.error == SCARD_S_SUCCESS ? atrBytes : 0);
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
