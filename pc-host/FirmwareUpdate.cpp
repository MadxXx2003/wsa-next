#include "FirmwareUpdate.h"
#include "Pn532Serial.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

namespace {
constexpr uint32_t kAppAddress = 0x08005800u;
constexpr uint32_t kFlashCapacity = 64u * 1024u;
constexpr uint32_t kBootBytes = 22528u;
constexpr uint32_t kMetadataBytes = 1024u;
constexpr uint32_t kMaxImage = kFlashCapacity - kBootBytes - kMetadataBytes;
constexpr size_t kDefaultChunk = 64;
constexpr size_t kMinChunk = 16;
constexpr size_t kMaxChunk = 256;

unsigned ReadUpdateSetting(const char* name, unsigned fallback,
                           unsigned minimum, unsigned maximum) {
    char value[32]{};
    const DWORD length = GetEnvironmentVariableA(name, value, sizeof(value));
    if (length == 0 || length >= sizeof(value)) return fallback;
    char* end = nullptr;
    const unsigned long parsed = std::strtoul(value, &end, 10);
    if (end == value || *end != 0 || parsed < minimum || parsed > maximum)
        return fallback;
    return static_cast<unsigned>(parsed);
}

uint32_t ReadLe32(const uint8_t* p) {
    return uint32_t(p[0]) | (uint32_t(p[1]) << 8) |
           (uint32_t(p[2]) << 16) | (uint32_t(p[3]) << 24);
}
void WriteLe16(uint8_t* p, uint16_t v) {
    p[0] = static_cast<uint8_t>(v); p[1] = static_cast<uint8_t>(v >> 8);
}
void WriteLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t size) {
    for (size_t i = 0; i < size; ++i) {
        crc ^= data[i];
        for (int bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}
uint32_t Crc32(const uint8_t* data, size_t size) {
    return Crc32Update(0xFFFFFFFFu, data, size) ^ 0xFFFFFFFFu;
}
bool ReadExact(HANDLE h, uint8_t* out, size_t size, DWORD timeoutMs) {
    size_t done = 0;
    const ULONGLONG start = GetTickCount64();
    while (done < size && GetTickCount64() - start < timeoutMs) {
        DWORD got = 0;
        if (ReadFile(h, out + done, static_cast<DWORD>(size - done), &got, nullptr) && got)
            done += got;
        else Sleep(5);
    }
    return done == size;
}
bool WriteAll(HANDLE h, const uint8_t* data, size_t size) {
    size_t done = 0;
    while (done < size) {
        DWORD sent = 0;
        if (!WriteFile(h, data + done, static_cast<DWORD>(size - done), &sent, nullptr) || !sent)
            return false;
        done += sent;
    }
    return true;
}
HANDLE OpenCom(const std::string& port) {
    const std::string path = port.rfind("\\\\.\\", 0) == 0 ? port : "\\\\.\\" + port;
    HANDLE h = CreateFileA(path.c_str(), GENERIC_READ | GENERIC_WRITE, 0, nullptr,
                           OPEN_EXISTING, 0, nullptr);
    if (h == INVALID_HANDLE_VALUE) return h;
    DCB dcb{}; dcb.DCBlength = sizeof(dcb);
    if (!GetCommState(h, &dcb)) { CloseHandle(h); return INVALID_HANDLE_VALUE; }
    dcb.BaudRate = 115200; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = ONESTOPBIT;
    dcb.fBinary = TRUE; dcb.fDtrControl = DTR_CONTROL_ENABLE; dcb.fRtsControl = RTS_CONTROL_ENABLE;
    if (!SetCommState(h, &dcb)) { CloseHandle(h); return INVALID_HANDLE_VALUE; }
    COMMTIMEOUTS timeouts{};
    timeouts.ReadIntervalTimeout = 20;
    timeouts.ReadTotalTimeoutConstant = 50;
    timeouts.ReadTotalTimeoutMultiplier = 2;
    timeouts.WriteTotalTimeoutConstant = 2000;
    timeouts.WriteTotalTimeoutMultiplier = 10;
    if (!SetCommTimeouts(h, &timeouts)) { CloseHandle(h); return INVALID_HANDLE_VALUE; }
    SetupComm(h, 4096, 4096);
    // Do not purge RX after enabling DTR: the resident updater may send
    // its UPD1 banner immediately when this COM port opens.
    return h;
}
bool WaitForUpdaterPort(const std::string& port, HANDLE& handle, DWORD timeoutMs) {
    const ULONGLONG deadline = GetTickCount64() + timeoutMs;
    while (GetTickCount64() < deadline) {
        HANDLE candidate = OpenCom(port);
        if (candidate != INVALID_HANDLE_VALUE) {
            // Keep the same handle open while waiting. Repeatedly closing and
            // reopening toggles USB CDC DTR and can race the device's banner.
            while (GetTickCount64() < deadline) {
                uint8_t banner[4]{};
                const DWORD remaining = static_cast<DWORD>(
                    std::min<ULONGLONG>(500, deadline - GetTickCount64()));
                if (ReadExact(candidate, banner, sizeof(banner), remaining) &&
                    std::memcmp(banner, "UPD1", 4) == 0) {
                    handle = candidate;
                    return true;
                }
            }
            CloseHandle(candidate);
        }
        Sleep(100);
    }
    return false;
}
bool ValidImage(const std::vector<uint8_t>& image) {
    if (image.size() < 8 || image.size() > kMaxImage || (image.size() & 1u)) return false;
    const uint32_t stack = ReadLe32(image.data());
    const uint32_t reset = ReadLe32(image.data() + 4);
    return stack >= 0x20000000u && stack <= 0x20005000u &&
           (reset & 1u) && (reset & ~1u) >= kAppAddress &&
           (reset & ~1u) < kAppAddress + image.size();
}
}

int RunFirmwareUpdate(const std::string& port, const std::string& firmwarePath) {
    std::ifstream file(firmwarePath, std::ios::binary);
    if (!file) { std::fprintf(stderr, "Updater: cannot open firmware file: %s\n", firmwarePath.c_str()); return 2; }
    std::vector<uint8_t> image((std::istreambuf_iterator<char>(file)), {});
    if (!ValidImage(image)) {
        std::fprintf(stderr, "Updater: invalid application image. Expected an even-sized app linked at 0x%08X, maximum %u bytes.\n",
                     kAppAddress, kMaxImage);
        return 2;
    }
    const uint32_t imageCrc = Crc32(image.data(), image.size());
    std::printf("Updater: image %zu bytes, CRC32 %08X\n", image.size(), imageCrc);
    std::printf("Updater: requesting resident USB updater on %s...\n", port.c_str());

    HANDLE h = INVALID_HANDLE_VALUE;
    if (!WaitForUpdaterPort(port, h, 4000)) {
        Pn532Serial app;
        std::string error;
        if (!app.Open(port, error, false)) {
            std::fprintf(stderr, "Updater: neither application nor resident updater responded: %s\\n", error.c_str());
            return 3;
        }
        if (!app.RequestBootloader()) {
            std::fprintf(stderr, "Updater: running firmware did not acknowledge update mode.\\n");
            app.Close(); return 3;
        }
        app.Close();
        Sleep(1200);
        if (!WaitForUpdaterPort(port, h, 20000)) {
            std::fprintf(stderr, "Updater: USB updater did not announce itself on %s.\\n", port.c_str());
            return 4;
        }
    }
    const uint8_t hello[12] = {'F','W','U','1'};
    uint8_t header[12]; std::copy(std::begin(hello), std::end(hello), header);
    WriteLe32(header + 4, static_cast<uint32_t>(image.size()));
    WriteLe32(header + 8, imageCrc);
    if (!WriteAll(h, header, sizeof(header))) {
        std::fprintf(stderr, "Updater: failed to send image header.\n"); CloseHandle(h); return 5;
    }
    std::array<uint8_t, 4> reply{};
    if (!ReadExact(h, reply.data(), reply.size(), 30000) || std::string(reply.begin(), reply.end()) != "RDY1") {
        std::fprintf(stderr, "Updater: device rejected image header or flash erase failed.\n"); CloseHandle(h); return 5;
    }

    size_t chunkSize = ReadUpdateSetting("WSA_UPDATE_CHUNK", kDefaultChunk, kMinChunk, kMaxChunk);
    chunkSize &= ~size_t(1);
    if (chunkSize < kMinChunk) chunkSize = kMinChunk;
    const unsigned packetDelayMs = ReadUpdateSetting("WSA_UPDATE_DELAY_MS", 2, 0, 1000);
    std::printf("Updater: USB packet size %zu bytes, inter-packet delay %u ms\n", chunkSize, packetDelayMs);

    size_t offset = 0;
    while (offset < image.size()) {
        const uint16_t count = static_cast<uint16_t>(std::min(chunkSize, image.size() - offset));
        uint8_t packetHeader[14] = {'D','A','T','A'};
        WriteLe32(packetHeader + 4, static_cast<uint32_t>(offset));
        WriteLe16(packetHeader + 8, count);
        uint32_t crc = Crc32Update(0xFFFFFFFFu, packetHeader + 4, 6);
        crc = Crc32Update(crc, image.data() + offset, count) ^ 0xFFFFFFFFu;
        WriteLe32(packetHeader + 10, crc);
        std::vector<uint8_t> packet(sizeof(packetHeader) + count);
        std::memcpy(packet.data(), packetHeader, sizeof(packetHeader));
        std::memcpy(packet.data() + sizeof(packetHeader), image.data() + offset, count);
        if (!WriteAll(h, packet.data(), packet.size())) {
            std::fprintf(stderr, "Updater: USB write failed at offset 0x%zX.\\n", offset);
            CloseHandle(h); return 6;
        }
        uint8_t status[4]{};
        if (!ReadExact(h, status, sizeof(status), 20000)) {
            std::fprintf(stderr, "Updater: timed out waiting for the device response at offset 0x%zX.\\n", offset);
            CloseHandle(h); return 6;
        }
        if (std::memcmp(status, "ACK1", 4) != 0) {
            const char code[5] = {
                static_cast<char>(status[0]), static_cast<char>(status[1]),
                static_cast<char>(status[2]), static_cast<char>(status[3]), 0
            };
            const char* reason = "unknown updater response";
            if (std::strcmp(code, "ERRP") == 0) reason = "invalid DATA packet header, offset, or length";
            else if (std::strcmp(code, "ERRT") == 0) reason = "timed out receiving the DATA packet";
            else if (std::strcmp(code, "ECRC") == 0) reason = "DATA packet CRC mismatch";
            else if (std::strcmp(code, "EFLA") == 0) reason = "STM32 flash programming failed after packet CRC validation";
            else if (std::strcmp(code, "ERRW") == 0) reason = "legacy updater reported packet CRC mismatch or flash programming failure";
            else if (std::strcmp(code, "ERRD") == 0) reason = "invalid finalization record";
            else if (std::strcmp(code, "ERRV") == 0) reason = "final image verification failed";
            else if (std::strcmp(code, "ERRM") == 0) reason = "could not clear the updater request marker";
            if (std::strcmp(code, "ECRC") == 0) {
                uint8_t crcDetail[8]{};
                if (ReadExact(h, crcDetail, sizeof(crcDetail), 1200)) {
                    std::fprintf(stderr,
                        "Updater: ECRC at offset 0x%zX, length %u; device calculated %08X, host supplied %08X.\n",
                        offset, count, ReadLe32(crcDetail), ReadLe32(crcDetail + 4));
                } else {
                    std::fprintf(stderr,
                        "Updater: ECRC at offset 0x%zX, length %u; no CRC detail received (older updater or truncated reply).\n",
                        offset, count);
                }
            } else {
                std::fprintf(stderr, "Updater: device returned %s at offset 0x%zX (%s).\n", code, offset, reason);
            }
            CloseHandle(h); return 6;
        }
        uint8_t nextOffset[4]{};
        if (!ReadExact(h, nextOffset, sizeof(nextOffset), 5000) ||
            ReadLe32(nextOffset) != offset + count) {
            std::fprintf(stderr, "Updater: invalid ACK offset at 0x%zX.\n", offset);
            CloseHandle(h); return 6;
        }
        offset += count;
        if (packetDelayMs) Sleep(packetDelayMs);
        std::printf("\rUpdater: flashed %zu / %zu bytes", offset, image.size());
        std::fflush(stdout);
    }
    uint8_t done[8] = {'D','O','N','E'};
    WriteLe32(done + 4, imageCrc);
    if (!WriteAll(h, done, sizeof(done))) {
        std::fprintf(stderr, "\nUpdater: failed to send DONE finalization record (Windows error %lu).\n",
                     GetLastError());
        CloseHandle(h); return 7;
    }
    if (!ReadExact(h, reply.data(), reply.size(), 10000)) {
        std::fprintf(stderr,
            "\nUpdater: no complete final response received; partial bytes %02X %02X %02X %02X. "
            "The device may have reset or disconnected before replying.\n",
            reply[0], reply[1], reply[2], reply[3]);
        CloseHandle(h); return 7;
    }
    if (std::string(reply.begin(), reply.end()) != "OKAY") {
        std::fprintf(stderr,
            "\nUpdater: device rejected final verification; response '%c%c%c%c' "
            "(hex %02X %02X %02X %02X).\n",
            reply[0], reply[1], reply[2], reply[3],
            reply[0], reply[1], reply[2], reply[3]);
        CloseHandle(h); return 7;
    }
    CloseHandle(h);
    std::printf("\nUpdater: flash verified; board is restarting.\n");
    return 0;
}
