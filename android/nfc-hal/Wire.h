// WSA-Next © 2026 Marek Wesołowski
// Android-side framing for the Windows bridge. Keep in sync with pc-host/Protocol.h.
#pragma once

#include <array>
#include <cstdint>
#include <span>
#include <vector>

namespace WN::Nfc::Wire {
inline constexpr std::array<std::uint8_t, 4> kMagic{'W', 'S', 'N', 'F'};
inline constexpr std::uint8_t kVersion = 2;
inline constexpr std::size_t kHeaderSize = 10;
inline constexpr std::size_t kMaxPayload = 1024 * 1024;

enum class Type : std::uint8_t {
    Hello = 1, ReaderState = 2, ApduRequest = 3, ApduResponse = 4, Error = 5, Close = 6,
    FrameRequest = 7, FrameResponse = 8,
    DepActivateRequest = 9, DepActivateResponse = 10,
    DepDataRequest = 11, DepDataResponse = 12,
    DepReleaseRequest = 13, DepReleaseResponse = 14
};

struct Frame {
    Type type{};
    std::vector<std::uint8_t> payload;
};

inline std::vector<std::uint8_t> Encode(Type type, std::span<const std::uint8_t> payload) {
    if (static_cast<std::uint8_t>(type) < 1 ||
        static_cast<std::uint8_t>(type) > static_cast<std::uint8_t>(Type::DepReleaseResponse) ||
        payload.size() > kMaxPayload) return {};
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
}  // namespace WN::Nfc::Wire
