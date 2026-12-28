#include "SerialProtocol.h"

namespace Pn532Wire {
namespace {
constexpr size_t kHeaderSize = 10;
constexpr size_t kFrameOverhead = kHeaderSize + 2;
constexpr uint32_t kFrameTimeoutMs = 100;

bool ExtractFrame(uint8_t* buffer, size_t& used, Frame& frame) {
    while (used >= 4 &&
           !(buffer[0] == kMagic[0] && buffer[1] == kMagic[1] &&
             buffer[2] == kMagic[2] && buffer[3] == kMagic[3])) {
        for (size_t i = 1; i < used; ++i) buffer[i - 1] = buffer[i];
        --used;
    }
    if (used < kHeaderSize) return false;

    if (buffer[4] != kVersion) {
        for (size_t i = 1; i < used; ++i) buffer[i - 1] = buffer[i];
        --used;
        return false;
    }

    const uint16_t length = static_cast<uint16_t>(buffer[8]) |
                            (static_cast<uint16_t>(buffer[9]) << 8);
    if (length > kMaxPayload) {
        used = 0;
        return false;
    }

    const size_t total = kHeaderSize + length + 2;
    if (used < total) return false;

    uint8_t crcInput[6 + kMaxPayload];
    for (size_t i = 0; i < 6; ++i) crcInput[i] = buffer[4 + i];
    for (uint16_t i = 0; i < length; ++i)
        crcInput[6 + i] = buffer[kHeaderSize + i];

    const uint16_t expected = Crc16(crcInput, 6 + length);
    const uint16_t received = static_cast<uint16_t>(buffer[total - 2]) |
                              (static_cast<uint16_t>(buffer[total - 1]) << 8);

    if (expected != received) {
        for (size_t i = 1; i < used; ++i) buffer[i - 1] = buffer[i];
        --used;
        return false;
    }

    frame.type = static_cast<Type>(buffer[5]);
    frame.sequence = static_cast<uint16_t>(buffer[6]) |
                     (static_cast<uint16_t>(buffer[7]) << 8);
    frame.length = length;
    for (uint16_t i = 0; i < length; ++i)
        frame.payload[i] = buffer[kHeaderSize + i];

    const size_t remaining = used - total;
    for (size_t i = 0; i < remaining; ++i) buffer[i] = buffer[total + i];
    used = remaining;
    return true;
}
}

uint16_t Crc16(const uint8_t* data, size_t length) {
    uint16_t crc = 0xFFFF;
    for (size_t i = 0; i < length; ++i) {
        crc ^= static_cast<uint16_t>(data[i]) << 8;
        for (uint8_t bit = 0; bit < 8; ++bit) {
            crc = (crc & 0x8000) ? static_cast<uint16_t>((crc << 1) ^ 0x1021)
                                 : static_cast<uint16_t>(crc << 1);
        }
    }
    return crc;
}

bool Send(Print& serial, Type type, uint16_t sequence,
          const uint8_t* payload, uint16_t length) {
    if (length > kMaxPayload || (length && payload == nullptr)) return false;

    uint8_t header[kHeaderSize] = {
        kMagic[0], kMagic[1], kMagic[2], kMagic[3],
        kVersion, static_cast<uint8_t>(type),
        static_cast<uint8_t>(sequence),
        static_cast<uint8_t>(sequence >> 8),
        static_cast<uint8_t>(length),
        static_cast<uint8_t>(length >> 8)
    };

    uint8_t crcInput[6 + kMaxPayload];
    for (size_t i = 0; i < 6; ++i) crcInput[i] = header[4 + i];
    for (uint16_t i = 0; i < length; ++i) crcInput[6 + i] = payload[i];
    const uint16_t crc = Crc16(crcInput, 6 + length);

    // Print::write may accept fewer bytes than requested. Do not report a
    // complete PN32 frame unless every header, payload and CRC byte was queued.
    const auto writeAll = [&serial](const uint8_t* bytes, size_t count) {
        size_t written = 0;
        while (written < count) {
            const size_t chunk = serial.write(bytes + written, count - written);
            if (chunk == 0) return false;
            written += chunk;
        }
        return true;
    };
    if (!writeAll(header, sizeof(header))) return false;
    if (length && !writeAll(payload, length)) return false;
    const uint8_t crcBytes[2] = {
        static_cast<uint8_t>(crc), static_cast<uint8_t>(crc >> 8)
    };
    return writeAll(crcBytes, sizeof(crcBytes));
}

bool Receive(Stream& serial, Frame& frame) {
    static uint8_t buffer[kFrameOverhead + kMaxPayload];
    static size_t used = 0;
    static uint32_t lastByteAt = 0;

    // First drain any complete frame left behind when a previous USB packet
    // contained more than one protocol frame.
    if (ExtractFrame(buffer, used, frame)) return true;

    while (serial.available() > 0) {
        const int value = serial.read();
        if (value < 0) break;
        if (used == 0) lastByteAt = millis();
        if (used < sizeof(buffer)) {
            buffer[used++] = static_cast<uint8_t>(value);
        } else {
            used = 0;
            continue;
        }
        lastByteAt = millis();

        if (ExtractFrame(buffer, used, frame)) return true;
    }

    if (used && static_cast<uint32_t>(millis() - lastByteAt) > kFrameTimeoutMs)
        used = 0;
    return false;
}

} // namespace Pn532Wire
