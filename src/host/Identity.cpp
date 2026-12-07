// WSA-Next © 2026 Marek Wesołowski - wesmar
#include <winsock2.h>
#include <Windows.h>
#include <bcrypt.h>
#include <dpapi.h>
#include "host/Identity.h"
#include "bluetooth/Log.h"
#include "host/Guest.h"
#include "support/Config.h"
#include <array>
#include <cstring>
#include <mutex>
#include <optional>
#include <span>
#include <vector>

#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

namespace WN::Host {
namespace {

using Seed = std::array<BYTE, 32>;

std::mutex g_seedLock;  // the first use makes the seed: one maker at a time

constexpr wchar_t kSeedValue[] = L"IdentitySeed";  // REG_BINARY under Config::kRegKey: the DPAPI blob
constexpr char kEntropy[] = "WSA-Next device identity";       // DPAPI's additional entropy
constexpr char kSerialLabel[] = "WSA-Next serial number 1";   // HMAC message: other numbers get labels of their own
constexpr char kAlphabet[] = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ";  // 34 characters: no I or O
constexpr std::uint32_t kMagic = 0x4F4E5253;                 // 'S','R','N','O' (elevate/protocol.h kIdentityMagic)
constexpr char kStored = 'K';

DATA_BLOB Blob(std::span<const BYTE> bytes) {
    return DATA_BLOB{static_cast<DWORD>(bytes.size()), const_cast<BYTE*>(bytes.data())};
}

DATA_BLOB EntropyBlob() {
    return DATA_BLOB{static_cast<DWORD>(sizeof kEntropy - 1), reinterpret_cast<BYTE*>(const_cast<char*>(kEntropy))};
}

std::optional<Seed> Unprotect(const std::vector<BYTE>& stored) {
    DATA_BLOB in = Blob(stored), entropy = EntropyBlob(), out{};
    if (!CryptUnprotectData(&in, nullptr, &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return std::nullopt;
    std::optional<Seed> seed;
    if (out.cbData == Seed{}.size()) std::memcpy(seed.emplace().data(), out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    return seed;
}

std::vector<BYTE> Protect(const Seed& seed) {
    DATA_BLOB in = Blob(seed), entropy = EntropyBlob(), out{};
    if (!CryptProtectData(&in, L"WSA-Next device identity", &entropy, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) return {};
    std::vector<BYTE> blob(out.pbData, out.pbData + out.cbData);
    LocalFree(out.pbData);
    return blob;
}

std::vector<BYTE> ReadStored() {
    DWORD bytes = 0;
    if (RegGetValueW(HKEY_CURRENT_USER, Config::kRegKey, kSeedValue, RRF_RT_REG_BINARY, nullptr, nullptr, &bytes) != ERROR_SUCCESS || bytes == 0)
        return {};
    std::vector<BYTE> blob(bytes);
    if (RegGetValueW(HKEY_CURRENT_USER, Config::kRegKey, kSeedValue, RRF_RT_REG_BINARY, nullptr, blob.data(), &bytes) != ERROR_SUCCESS) return {};
    blob.resize(bytes);
    return blob;
}

// The seed DPAPI keeps for this user; made and stored the first time (`make`). A stored blob this
// user cannot open (settings copied from another PC or user) is replaced: that is another device.
std::optional<Seed> LoadSeed(bool make) {
    if (const auto stored = ReadStored(); !stored.empty()) {
        if (auto seed = Unprotect(stored)) return seed;
        if (!make) return std::nullopt;
        Bt::Log("identity: the stored seed belongs to another Windows user or PC, a new one is made");
    }
    if (!make) return std::nullopt;
    Seed seed{};
    if (!BCRYPT_SUCCESS(BCryptGenRandom(nullptr, seed.data(), static_cast<ULONG>(seed.size()), BCRYPT_USE_SYSTEM_PREFERRED_RNG))) return std::nullopt;
    const std::vector<BYTE> blob = Protect(seed);
    if (blob.empty() || RegSetKeyValueW(HKEY_CURRENT_USER, Config::kRegKey, kSeedValue, REG_BINARY, blob.data(),
                                        static_cast<DWORD>(blob.size())) != ERROR_SUCCESS) {
        SecureZeroMemory(seed.data(), seed.size());
        return std::nullopt;  // a seed that is not kept would give another number at every start
    }
    Bt::Log("identity: a new device seed was made for this Windows user (DPAPI)");
    return seed;
}

std::optional<std::array<BYTE, 32>> Hmac(const Seed& key, std::string_view message) {
    BCRYPT_ALG_HANDLE algorithm = nullptr;
    BCRYPT_HASH_HANDLE hash = nullptr;
    std::array<BYTE, 32> mac{};
    const bool ok = BCRYPT_SUCCESS(BCryptOpenAlgorithmProvider(&algorithm, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG)) &&
                    BCRYPT_SUCCESS(BCryptCreateHash(algorithm, &hash, nullptr, 0, const_cast<BYTE*>(key.data()), static_cast<ULONG>(key.size()), 0)) &&
                    BCRYPT_SUCCESS(BCryptHashData(hash, reinterpret_cast<BYTE*>(const_cast<char*>(message.data())), static_cast<ULONG>(message.size()), 0)) &&
                    BCRYPT_SUCCESS(BCryptFinishHash(hash, mac.data(), static_cast<ULONG>(mac.size()), 0));
    if (hash) BCryptDestroyHash(hash);
    if (algorithm) BCryptCloseAlgorithmProvider(algorithm, 0);
    if (!ok) return std::nullopt;
    return mac;
}

// 14 characters: 7 from each of two 64-bit words of the HMAC (34^7 < 2^64, a bias of no account).
std::string SerialText(const std::array<BYTE, 32>& mac) {
    std::string serial;
    for (int word = 0; word < 2; ++word) {
        std::uint64_t value = 0;
        std::memcpy(&value, mac.data() + word * 8, 8);
        for (int i = 0; i < 7; ++i) {
            serial += kAlphabet[value % (sizeof kAlphabet - 1)];
            value /= sizeof kAlphabet - 1;
        }
    }
    return serial;
}

bool SendAll(SOCKET socket, const char* data, std::size_t size) {
    for (std::size_t done = 0; done < size;) {
        const int n = ::send(socket, data + done, static_cast<int>(size - done), 0);
        if (n <= 0) return false;
        done += static_cast<std::size_t>(n);
    }
    return true;
}

}  // namespace

std::string DeviceSerial(bool make) {
    static std::string serial;
    std::lock_guard guard(g_seedLock);
    if (serial.empty()) {
        if (auto seed = LoadSeed(make)) {
            if (const auto mac = Hmac(*seed, kSerialLabel)) serial = SerialText(*mac);
            SecureZeroMemory(seed->data(), seed->size());
        }
    }
    return serial;
}

std::optional<std::array<std::uint8_t, 32>> IdentityKey(std::string_view label) {
    std::lock_guard guard(g_seedLock);
    auto seed = LoadSeed(true);
    if (!seed) return std::nullopt;
    auto key = Hmac(*seed, label);
    SecureZeroMemory(seed->data(), seed->size());
    return key;
}

void RunIdentity(std::stop_token stop) {
    const std::string serial = DeviceSerial();
    if (serial.empty()) {
        Bt::Log("identity: no serial number for Android (DPAPI or the random generator failed)");
        return;
    }
    Guest::Serve(
        kIdentityPort, "Android identity",
        [&serial](std::uintptr_t handle, std::stop_token) {
            const SOCKET socket = static_cast<SOCKET>(handle);
            std::string message(sizeof kMagic, '\0');
            std::memcpy(message.data(), &kMagic, sizeof kMagic);
            message += static_cast<char>(serial.size());
            message += serial;
            char reply = 0;
            if (!SendAll(socket, message.data(), message.size()) || ::recv(socket, &reply, 1, 0) != 1) return;
            if (reply != kStored) Bt::Log("identity: Android refused the serial number");
            // Kept open until WSA or this host ends (a stop shuts the socket down): a session that
            // ended would be connected again at once.
            char rest;
            while (::recv(socket, &rest, 1, 0) > 0) {
            }
        },
        stop);
}

}  // namespace WN::Host
