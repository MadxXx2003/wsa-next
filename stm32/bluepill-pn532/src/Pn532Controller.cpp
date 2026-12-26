#include "Pn532Controller.h"

#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif

// Pass reset=0 to leave the breakout's reset pin under its onboard pull-up.
// Connect the PN532 IRQ output to PB5.
Pn532Controller::Pn532Controller()
    : nfc_(PN532_IRQ_PIN, 0, &Wire) {}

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
