#pragma once

#include <Arduino.h>
#include <Adafruit_PN532.h>

class Pn532Controller {
public:
    Pn532Controller();
    bool begin();
    bool ready() const { return ready_; }
    uint32_t firmwareVersion() const { return firmwareVersion_; }
    uint8_t chipVersion() const { return static_cast<uint8_t>(firmwareVersion_ >> 24); }
    uint8_t firmwareMajor() const { return static_cast<uint8_t>(firmwareVersion_ >> 16); }
    uint8_t firmwareMinor() const { return static_cast<uint8_t>(firmwareVersion_ >> 8); }
    uint8_t supportFlags() const { return static_cast<uint8_t>(firmwareVersion_); }

private:
    Adafruit_PN532 nfc_;
    bool ready_ = false;
    uint32_t firmwareVersion_ = 0;
};
