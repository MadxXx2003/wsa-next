#include "Pn532Controller.h"

#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif

// Adafruit_PN532 uses -1 as the sentinel for an unused reset pin.
// Passing 0 would actively toggle MCU pin 0 during begin().
Pn532Controller::Pn532Controller()
    : nfc_(PN532_IRQ_PIN, 0xFF, &Wire) {}

bool Pn532Controller::begin() {
    ready_ = false;
    firmwareVersion_ = 0;

    Wire.begin();
    Wire.setClock(100000);

    nfc_.begin();
    firmwareVersion_ = nfc_.getFirmwareVersion();
    if (firmwareVersion_ == 0) return false;

    if (!nfc_.SAMConfig()) {
        firmwareVersion_ = 0;
        return false;
    }

    ready_ = true;
    return true;
}
