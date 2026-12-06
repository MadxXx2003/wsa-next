// WSA-Next © 2026 Marek Wesołowski - wesmar
// Windows PC/SC endpoint of the virtual NFC controller.
#pragma once

#include <cstdint>
#include <stop_token>

namespace WN::Nfc {

inline constexpr std::uint32_t kBridgePort = 0x57534E46;  // "WSNF"

void RunBridge(std::stop_token stop);

}  // namespace WN::Nfc
