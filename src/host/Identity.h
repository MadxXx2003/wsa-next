// WSA-Next © 2026 Marek Wesołowski - wesmar
// The installation's own identity in Android: a serial number (ro.serialno) of its own on every PC
// and for every Windows user, so WSA-Next installations are not one device many times over.
//
// A random seed of 32 bytes, made once, stays in the user's settings protected by DPAPI
// (CryptProtectData: only this Windows user on this PC reads it back). The serial number is
// HMAC-SHA256(seed, label) written as 14 characters of 0-9 and A-Z without I and O, the way phone
// serial numbers look. An uninstallation that keeps the Android data keeps the settings, and the
// seed with them: the kept Android stays the same device. "Remove everything" deletes both: the
// next installation is a new device, as its Android data is new too.
//
// In Android, wsa-elevated listens on vsock "WSID" (device/wsa/wsa_x86_64/elevate/protocol.h) and
// keeps the number in persist.wsa.serialno, from which init sets ro.serialno.
#pragma once
#include <array>
#include <cstdint>
#include <optional>
#include <stop_token>
#include <string>
#include <string_view>

namespace WN::Host {

inline constexpr std::uint32_t kIdentityPort = 0x57534944;  // "WSID"

// This installation's serial number; empty when DPAPI or the random generator fails. `make`: make
// and store the seed when there is none yet (the background host); false only reads (`status`,
// which must not leave settings behind after a total removal).
std::string DeviceSerial(bool make = true);

// Another secret of this installation: HMAC-SHA256(seed, `label`), the seed made when there is none
// (host/Share.cpp derives the password of Android's drive from it). Empty when DPAPI fails.
std::optional<std::array<std::uint8_t, 32>> IdentityKey(std::string_view label);

// Hands the serial number to Android at every start of WSA, until `stop`.
void RunIdentity(std::stop_token stop);

}  // namespace WN::Host
