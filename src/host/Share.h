// WSA-Next © 2026 Marek Wesołowski - wesmar
// Android's storage as a drive in Windows (github.com/wesmar/wsa-next/discussions/90): setting
// "AndroidDrive", off by default, applied to the running host like Bluetooth.
//
// In Android, wsa-smbd hands /sdcard (/data/media/0) to the kernel's SMB server, which listens on
// Android's loopback only (device/wsa/wsa_x86_64/smb). While the setting is on and WSA runs, this
// host:
// - turns the drive on in Android over vsock "WSSM" with the NT hash of its password. The password
//   is derived from the seed DPAPI keeps for this Windows user (host/Identity.h): nobody types it,
//   and it is not stored anywhere;
// - listens on 127.0.0.1 on a port Windows picks (Windows' SMB client reaches no other loopback
//   address: 127.0.0.2 fails with 1231 before it connects), and relays each connection to Android
//   over vsock. The drive does not depend on WSA's network mode or Android's
//   address, and nothing outside this PC reaches it;
// - maps \\127.0.0.1\Android to a free drive letter in the user's own logon session (this host runs
//   elevated, Explorer does not) with that port, and removes the mapping when WSA or the setting
//   ends. SMB on a port other than 445 needs Windows 11 24H2 (build 26100).
#pragma once
#include <cstdint>
#include <stop_token>
#include <string>

namespace WN::Host {

inline constexpr std::uint32_t kSharePort = 0x5753534D;  // "WSSM"

// Windows maps SMB shares on a port other than 445 (Windows 11 24H2, build 26100, and later).
[[nodiscard]] bool AndroidDriveSupported();

// The drive letter while the drive is mapped ("Z:"); empty otherwise. Any process (the settings).
[[nodiscard]] std::wstring AndroidDriveLetter();

// Keeps the drive while WSA runs, until `stop`.
void RunAndroidDrive(std::stop_token stop);

}  // namespace WN::Host
