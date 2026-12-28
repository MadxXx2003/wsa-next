// WSA-Next © 2026 Marek Wesołowski - wesmar
// Wire framing shared by the Windows PC/SC bridge and Android NFC HAL.
// All multi-byte fields are network byte order. One frame carries one protocol message.
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <span>
#include <stdexcept>
#include <vector>

namespace WN::Nfc::Wire {

inline constexpr std::array<std::uint8_t, 4> kMagic{'W', 'S', 'N', 'F'};
inline constexpr std::uint8_t kVersion = 2;
inline constexpr std::size_t kHeaderSize = 10;
inline constexpr std::size_t kMaxPayload = 1024 * 1024;
inline constexpr std::size_t kMaxBuffered = 2 * (kHeaderSize + kMaxPayload);

enum class Type : std::uint8_t {
    Hello = 1,
    ReaderState = 2,
    ApduRequest = 3,
    ApduResponse = 4,
    Error = 5,
    Close = 6,
    FrameRequest = 7,
    FrameResponse = 8,
    DepActivateRequest = 9,
    DepActivateResponse = 10,
    DepDataRequest = 11,
    DepDataResponse = 12,
    DepReleaseRequest = 13,
    DepReleaseResponse = 14,
};

struct Frame {
    Type type{};
    std::vector<std::uint8_t> payload;
};

inline bool IsKnownType(std::uint8_t value) noexcept {
    return value >= static_cast<std::uint8_t>(Type::Hello) &&
           value <= static_cast<std::uint8_t>(Type::DepReleaseResponse);
}

inline std::vector<std::uint8_t> Encode(Type type, std::span<const std::uint8_t> payload) {
    if (!IsKnownType(static_cast<std::uint8_t>(type)) || payload.size() > kMaxPayload)
        throw std::invalid_argument("invalid NFC frame");
    std::vector<std::uint8_t> bytes;
    bytes.reserve(kHeaderSize + payload.size());
    bytes.insert(bytes.end(), kMagic.begin(), kMagic.end());
    bytes.push_back(kVersion);
    bytes.push_back(static_cast<std::uint8_t>(type));
    const auto length = static_cast<std::uint32_t>(payload.size());
    bytes.push_back(static_cast<std::uint8_t>(length >> 24));
    bytes.push_back(static_cast<std::uint8_t>(length >> 16));
    bytes.push_back(static_cast<std::uint8_t>(length >> 8));
    bytes.push_back(static_cast<std::uint8_t>(length));
    bytes.insert(bytes.end(), payload.begin(), payload.end());
    return bytes;
}

// Incremental stream decoder: Feed() accepts arbitrary TCP/vsock chunks; Next() returns
// complete frames only. A malformed header permanently fails the decoder.
class Decoder {
public:
    bool Feed(std::span<const std::uint8_t> bytes) {
        if (m_failed || bytes.size() > kMaxBuffered - m_buffer.size()) {
            m_failed = true;
            m_buffer.clear();
            return false;
        }
        m_buffer.insert(m_buffer.end(), bytes.begin(), bytes.end());
        return true;
    }

    std::optional<Frame> Next() {
        if (m_failed || m_buffer.size() < kHeaderSize) return std::nullopt;
        for (std::size_t i = 0; i < kMagic.size(); ++i) {
            if (m_buffer[i] != kMagic[i]) return Fail();
        }
        if (m_buffer[4] != kVersion || !IsKnownType(m_buffer[5])) return Fail();

        const std::size_t length = (static_cast<std::size_t>(m_buffer[6]) << 24) |
                                   (static_cast<std::size_t>(m_buffer[7]) << 16) |
                                   (static_cast<std::size_t>(m_buffer[8]) << 8) |
                                   static_cast<std::size_t>(m_buffer[9]);
        if (length > kMaxPayload) return Fail();
        const std::size_t total = kHeaderSize + length;
        if (m_buffer.size() < total) return std::nullopt;

        Frame frame;
        frame.type = static_cast<Type>(m_buffer[5]);
        frame.payload.assign(m_buffer.begin() + static_cast<std::ptrdiff_t>(kHeaderSize),
                             m_buffer.begin() + static_cast<std::ptrdiff_t>(total));
        m_buffer.erase(m_buffer.begin(), m_buffer.begin() + static_cast<std::ptrdiff_t>(total));
        return frame;
    }

    [[nodiscard]] bool failed() const noexcept { return m_failed; }
    [[nodiscard]] std::size_t buffered() const noexcept { return m_buffer.size(); }

private:
    std::optional<Frame> Fail() {
        m_failed = true;
        m_buffer.clear();
        return std::nullopt;
    }

    std::vector<std::uint8_t> m_buffer;
    bool m_failed = false;
};

}  // namespace WN::Nfc::Wire
