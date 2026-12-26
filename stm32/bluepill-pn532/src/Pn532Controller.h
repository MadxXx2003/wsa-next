#pragma once

#include <Arduino.h>
#include <Adafruit_PN532.h>

struct Pn532Target {
    uint8_t uid[10]{};
    uint8_t uidLength = 0;
    uint8_t atqa[2]{};
    uint8_t sak = 0;
};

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

    // Performs one bounded NFC-A poll. Returns true only for a valid target.
    bool pollTypeA(Pn532Target& target, uint16_t timeoutMs = 35);

private:
    Adafruit_PN532 nfc_;
    bool ready_ = false;
    uint32_t firmwareVersion_ = 0;
};
