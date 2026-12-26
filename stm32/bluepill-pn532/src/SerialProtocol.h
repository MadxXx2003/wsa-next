#pragma once

#include <Arduino.h>
#include <stdint.h>

namespace Pn532Wire {

static constexpr uint8_t kVersion = 1;
static constexpr size_t kMaxPayload = 256;
static constexpr uint8_t kMagic[4] = {'P', 'N', '3', '2'};

enum class Type : uint8_t {
    Hello = 0x01,
    Capabilities = 0x02,
    Ping = 0x03,
    Pong = 0x04,
    DeviceInfo = 0x10,
    Error = 0x7F
};

struct Frame {
    Type type{};
    uint16_t sequence = 0;
    uint16_t length = 0;
    uint8_t payload[kMaxPayload]{};
};

uint16_t Crc16(const uint8_t* data, size_t length);
bool Send(HardwareSerial& serial, Type type, uint16_t sequence,
          const uint8_t* payload, uint16_t length);
bool Receive(HardwareSerial& serial, Frame& frame);

} // namespace Pn532Wire
