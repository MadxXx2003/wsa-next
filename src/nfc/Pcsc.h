// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows PC/SC access to a contact smart-card reader.
#pragma once

#include <Windows.h>
#include <winscard.h>
#include <cstdint>
#include <memory>
#include <span>
#include <string_view>
#include <string>
#include <vector>

namespace WN::Nfc {

struct Reader {
    std::wstring name;
    LONG error = SCARD_S_SUCCESS;
    DWORD protocol = 0;
    std::vector<std::uint8_t> atr;
};

struct Scan {
    LONG error = SCARD_S_SUCCESS;
    std::vector<Reader> readers;
};

struct TransmitResult {
    LONG error = SCARD_S_SUCCESS;
    std::vector<std::uint8_t> response;
};

// A persistent PC/SC connection. APDUs are sent only when Exchange() is explicitly called.
class Connection {
public:
    ~Connection();
    Connection(const Connection&) = delete;
    Connection& operator=(const Connection&) = delete;

    static std::unique_ptr<Connection> Open(std::wstring_view reader, LONG& error);
    TransmitResult Exchange(std::span<const std::uint8_t> apdu);

    [[nodiscard]] const std::wstring& reader() const noexcept { return m_reader; }
    [[nodiscard]] DWORD protocol() const noexcept { return m_protocol; }
    [[nodiscard]] const std::vector<std::uint8_t>& atr() const noexcept { return m_atr; }

private:
    Connection(SCARDCONTEXT context, SCARDHANDLE card, std::wstring reader, DWORD protocol,
               std::vector<std::uint8_t> atr);

    SCARDCONTEXT m_context{};
    SCARDHANDLE m_card{};
    std::wstring m_reader;
    DWORD m_protocol{};
    std::vector<std::uint8_t> m_atr;
};

// Enumerate PC/SC readers and inspect cards that can be connected.
// This is deliberately read-only: it does not transmit APDUs.
Scan Inspect();

}  // namespace WN::Nfc
