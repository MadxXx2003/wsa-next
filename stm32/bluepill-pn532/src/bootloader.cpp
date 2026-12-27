// WSA-Next resident USB updater for STM32F103C8.
// This is a small project-specific updater, NOT the Maple bootloader.
// It occupies the first 22 KiB. The application is linked at 0x08005800.
#include <Arduino.h>
#include <stdint.h>
#include <string.h>
#include "UpdateControl.h"

namespace {
constexpr uint32_t kAppAddress = WSA_UPDATE_APP_ADDRESS;
constexpr uint32_t kBootBytes = WSA_UPDATE_BOOT_BYTES;
constexpr uint32_t kPageBytes = 1024;
constexpr uint32_t kMetadataBytes = kPageBytes;
constexpr uint32_t kMaxChunk = 256;
constexpr uint32_t kIoTimeoutMs = 15000;
constexpr uint32_t kFlashSizeRegister = 0x1FFFF7E0u;

bool ReadExact(uint8_t* out, size_t length, uint32_t timeoutMs = kIoTimeoutMs) {
    size_t used = 0;
    const uint32_t started = millis();
    while (used < length && static_cast<uint32_t>(millis() - started) < timeoutMs) {
        while (Serial.available() > 0 && used < length) {
            const int value = Serial.read();
            if (value >= 0) out[used++] = static_cast<uint8_t>(value);
        }
        if (used < length) delay(1);
    }
    return used == length;
}
void WriteBytes(const uint8_t* data, size_t length) {
    Serial.write(data, length);
    Serial.flush();
}
void Reply(const char* text) { WriteBytes(reinterpret_cast<const uint8_t*>(text), 4); }
uint32_t ReadLe32(const uint8_t* p) {
    return static_cast<uint32_t>(p[0]) |
           (static_cast<uint32_t>(p[1]) << 8) |
           (static_cast<uint32_t>(p[2]) << 16) |
           (static_cast<uint32_t>(p[3]) << 24);
}
uint16_t ReadLe16(const uint8_t* p) {
    return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}
void WriteLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
uint32_t Crc32Update(uint32_t crc, const uint8_t* data, size_t length) {
    for (size_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc;
}
uint32_t Crc32(const uint8_t* data, size_t length) {
    return Crc32Update(0xFFFFFFFFu, data, length) ^ 0xFFFFFFFFu;
}
uint32_t FlashBytes() {
    const uint16_t kib = *reinterpret_cast<volatile const uint16_t*>(kFlashSizeRegister);
    return static_cast<uint32_t>(kib) * 1024u;
}
uint32_t FlashCrc(uint32_t address, uint32_t length);
bool ValidVectorTable(uint32_t flashEnd, uint32_t imageSize) {
    const uint32_t appEnd = flashEnd - kMetadataBytes;
    if (imageSize < 8u || imageSize > appEnd - kAppAddress) return false;
    const uint32_t stack = *reinterpret_cast<volatile const uint32_t*>(kAppAddress);
    const uint32_t reset = *reinterpret_cast<volatile const uint32_t*>(kAppAddress + 4u);
    return stack >= 0x20000000u && stack <= 0x20005000u &&
           (reset & 1u) != 0 && (reset & ~1u) >= kAppAddress &&
           (reset & ~1u) < kAppAddress + imageSize;
}
bool ValidApplication() {
    const uint32_t flashEnd = 0x08000000u + FlashBytes();
    if (FlashBytes() < kBootBytes + kMetadataBytes) return false;
    const uint32_t metadataAddress = flashEnd - kMetadataBytes;
    const volatile uint8_t* metadata =
        reinterpret_cast<volatile const uint8_t*>(metadataAddress);
    if (metadata[0] != 'W' || metadata[1] != 'S' ||
        metadata[2] != 'A' || metadata[3] != '1') return false;
    uint8_t header[12];
    for (uint8_t i = 0; i < sizeof(header); ++i) header[i] = metadata[i];
    const uint32_t imageSize = ReadLe32(header + 4);
    const uint32_t imageCrc = ReadLe32(header + 8);
    uint8_t metadataCrcBytes[4];
    for (uint8_t i = 0; i < 4; ++i) metadataCrcBytes[i] = metadata[12u + i];
    if (ReadLe32(metadataCrcBytes) != Crc32(header, sizeof(header))) return false;
    return ValidVectorTable(flashEnd, imageSize) &&
           FlashCrc(kAppAddress, imageSize) == imageCrc;
}
void JumpToApplication() {
    if (!ValidApplication()) return;
    const uint32_t stack = *reinterpret_cast<volatile const uint32_t*>(kAppAddress);
    const uint32_t reset = *reinterpret_cast<volatile const uint32_t*>(kAppAddress + 4u);
    __disable_irq();
    SysTick->CTRL = 0;
    SysTick->LOAD = 0;
    SysTick->VAL = 0;
    for (uint32_t i = 0; i < 8; ++i) {
        NVIC->ICER[i] = 0xFFFFFFFFu;
        NVIC->ICPR[i] = 0xFFFFFFFFu;
    }
    SCB->VTOR = kAppAddress;
    __set_MSP(stack);
    // The application is entered without a hardware reset. Restore the
    // reset-state global interrupt mask or USB/Cortex-M interrupt handlers
    // (and other application IRQs) will remain disabled after the handoff.
    __enable_irq();
    reinterpret_cast<void (*)()>(reset)();
    for (;;) {}
}
bool WaitFlash() {
    const uint32_t started = millis();
    while (FLASH->SR & FLASH_SR_BSY) {
        if (static_cast<uint32_t>(millis() - started) > 500u) return false;
    }
    return (FLASH->SR & (FLASH_SR_PGERR | FLASH_SR_WRPRTERR)) == 0;
}
bool UnlockFlash() {
    if (FLASH->CR & FLASH_CR_LOCK) {
        FLASH->KEYR = 0x45670123u;
        FLASH->KEYR = 0xCDEF89ABu;
    }
    return (FLASH->CR & FLASH_CR_LOCK) == 0;
}
bool ErasePage(uint32_t address) {
    if (!WaitFlash()) return false;
    FLASH->CR |= FLASH_CR_PER;
    FLASH->AR = address;
    FLASH->CR |= FLASH_CR_STRT;
    const bool ok = WaitFlash();
    FLASH->CR &= ~FLASH_CR_PER;
    return ok;
}
bool EraseApplication(uint32_t flashEnd) {
    if (!UnlockFlash() || flashEnd < kAppAddress + kMetadataBytes) return false;
    FLASH->SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
    const uint32_t appEnd = flashEnd - kMetadataBytes;
    for (uint32_t address = kAppAddress; address < appEnd; address += kPageBytes)
        if (!ErasePage(address)) return false;
    // Erase the validity record before touching application flash. If power
    // fails mid-update, startup will stay in this updater instead of jumping
    // into a partially written image.
    return ErasePage(appEnd);
}
bool ProgramBytes(uint32_t address, const uint8_t* data, uint16_t length) {
    if (!UnlockFlash()) return false;
    FLASH->SR = FLASH_SR_EOP | FLASH_SR_PGERR | FLASH_SR_WRPRTERR;
    FLASH->CR |= FLASH_CR_PG;
    for (uint16_t i = 0; i < length; i += 2) {
        const uint16_t low = data[i];
        const uint16_t high = (i + 1u < length) ? data[i + 1u] : 0xFFu;
        *reinterpret_cast<volatile uint16_t*>(address + i) =
            static_cast<uint16_t>(low | (high << 8));
        if (!WaitFlash()) { FLASH->CR &= ~FLASH_CR_PG; return false; }
    }
    FLASH->CR &= ~FLASH_CR_PG;
    return true;
}
uint32_t FlashCrc(uint32_t address, uint32_t length) {
    uint32_t crc = 0xFFFFFFFFu;
    const auto* data = reinterpret_cast<volatile const uint8_t*>(address);
    for (uint32_t i = 0; i < length; ++i) {
        crc ^= data[i];
        for (uint8_t bit = 0; bit < 8; ++bit)
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
    }
    return crc ^ 0xFFFFFFFFu;
}
bool WriteValidityRecord(uint32_t flashEnd, uint32_t imageSize, uint32_t imageCrc) {
    uint8_t record[16] = {'W','S','A','1'};
    WriteLe32(record + 4, imageSize);
    WriteLe32(record + 8, imageCrc);
    WriteLe32(record + 12, Crc32(record, 12));
    return ProgramBytes(flashEnd - kMetadataBytes, record, sizeof(record));
}
void ClearUpdateRequest() { WsaClearUpdateRequest(); }

bool WaitForUpdateHeader(uint8_t* header) {
    static constexpr uint8_t magic[4] = {'F','W','U','1'};
    uint8_t matched = 0;
    const uint32_t started = millis();
    while (static_cast<uint32_t>(millis() - started) < 30000u) {
        if (Serial.available() <= 0) { delay(1); continue; }
        const int value = Serial.read();
        if (value < 0) continue;
        const uint8_t byte = static_cast<uint8_t>(value);
        if (byte == magic[matched]) {
            header[matched++] = byte;
            if (matched == 4) return ReadExact(header + 4, 8, 30000);
        } else {
            matched = byte == magic[0] ? 1 : 0;
            if (matched) header[0] = byte;
        }
    }
    return false;
}
bool ReceiveAndInstall() {
    uint8_t header[12]{};
    if (!WaitForUpdateHeader(header)) return false;
    const uint32_t imageSize = ReadLe32(header + 4);
    const uint32_t expectedCrc = ReadLe32(header + 8);
    const uint32_t flashEnd = 0x08000000u + FlashBytes();
    if (imageSize < 8u || imageSize > flashEnd - kAppAddress ||
        (imageSize & 1u) != 0) {
        Reply("ERRS"); return false;
    }
    if (!EraseApplication(flashEnd)) { Reply("ERRE"); return false; }
    Reply("RDY1");

    uint32_t offset = 0;
    uint8_t packetHeader[14]{};
    uint8_t chunk[kMaxChunk]{};
    while (offset < imageSize) {
        if (!ReadExact(packetHeader, sizeof(packetHeader))) { Reply("ERRT"); return false; }
        if (memcmp(packetHeader, "DATA", 4) != 0) { Reply("ERRP"); return false; }
        const uint32_t packetOffset = ReadLe32(packetHeader + 4);
        const uint16_t count = ReadLe16(packetHeader + 8);
        const uint32_t packetCrc = ReadLe32(packetHeader + 10);
        if (packetOffset != offset || count == 0 || count > kMaxChunk ||
            count > imageSize - offset) { Reply("ERRP"); return false; }
        if (!ReadExact(chunk, count)) { Reply("ERRT"); return false; }
        uint32_t crc = Crc32Update(0xFFFFFFFFu, packetHeader + 4, 6);
        crc = Crc32Update(crc, chunk, count) ^ 0xFFFFFFFFu;
        // Keep transport-integrity failures separate from MCU flash failures.
        // This lets the host diagnose the first failing layer without guessing.
        if (crc != packetCrc) {
            // ECRC is a 12-byte diagnostic record: magic, calculated CRC,
            // and CRC supplied by the host (all CRC fields little-endian).
            // Emit it in one write so the host cannot observe a split record.
            uint8_t diagnostic[12] = {'E','C','R','C'};
            WriteLe32(diagnostic + 4, crc);
            WriteLe32(diagnostic + 8, packetCrc);
            WriteBytes(diagnostic, sizeof(diagnostic));
            return false;
        }
        if (!ProgramBytes(kAppAddress + offset, chunk, count)) {
            Reply("EFLA"); return false;
        }
        offset += count;
        uint8_t ack[8] = {'A','C','K','1'};
        WriteLe32(ack + 4, offset);
        WriteBytes(ack, sizeof(ack));
    }

    uint8_t done[8]{};
    if (!ReadExact(done, sizeof(done)) || memcmp(done, "DONE", 4) != 0 ||
        ReadLe32(done + 4) != expectedCrc) { Reply("ERRD"); return false; }
    // The metadata page was deliberately erased before programming so an
    // interrupted update cannot leave a stale image marked bootable. Recreate
    // the validity record only after the complete application CRC matches.
    if (FlashCrc(kAppAddress, imageSize) != expectedCrc) {
        Reply("ERRV"); return false;
    }
    if (!WriteValidityRecord(flashEnd, imageSize, expectedCrc)) {
        Reply("EFLA"); return false;
    }
    if (!ValidApplication()) {
        Reply("ERRV"); return false;
    }
    ClearUpdateRequest();
    Reply("OKAY");
    delay(250);
    NVIC_SystemReset();
    return true;
}
}

void setup() {
    if (!WsaUpdateRequested() && ValidApplication()) JumpToApplication();
    Serial.begin(115200);
    const uint32_t started = millis();
    while (!Serial && static_cast<uint32_t>(millis() - started) < 12000u) delay(10);
}
void loop() {
    if (Serial.available() > 0) {
        ReceiveAndInstall();
        return;
    }

    // Repeat the banner while the host is connected and no update header has
    // arrived. A one-shot edge-triggered banner can be lost during USB CDC
    // enumeration, DTR changes, or host-side receive-buffer setup.
    static uint32_t nextBannerAt = 0;
    if (static_cast<bool>(Serial)) {
        const uint32_t now = millis();
        if (static_cast<int32_t>(now - nextBannerAt) >= 0) {
            Reply("UPD1");
            nextBannerAt = now + 500u;
        }
    } else {
        nextBannerAt = 0;
    }
    delay(2);
}
