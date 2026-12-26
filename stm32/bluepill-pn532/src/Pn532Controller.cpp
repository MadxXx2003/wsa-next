#include "Pn532Controller.h"

#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif

// Adafruit_PN532 1.3.x keeps the last InListPassiveTarget response in this
// translation-unit global buffer. The public UID helper parses that same
// response but does not expose SENS_RES (ATQA) or SEL_RES (SAK).
// Keep this declaration synchronized with the pinned Adafruit library.
extern uint8_t pn532_packetbuffer[64];

// The I2C constructor takes uint8_t pins and internally stores them as int8_t.
// 0xFF therefore becomes -1, the library's no-reset-pin sentinel.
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

    // One activation attempt per poll; the main loop handles repeat polling
    // and target-removal debounce without an indefinitely blocking command.
    if (!nfc_.setPassiveActivationRetries(0x00)) {
        firmwareVersion_ = 0;
        return false;
    }

    ready_ = true;
    return true;
}

bool Pn532Controller::pollTypeA(Pn532Target& target, uint16_t timeoutMs) {
    target = {};
    if (!ready_) return false;

    uint8_t uid[10]{};
    uint8_t uidLength = 0;
    if (!nfc_.readPassiveTargetID(PN532_MIFARE_ISO14443A, uid, &uidLength, timeoutMs))
        return false;

    // The PN532 InListPassiveTarget response is:
    // NbTg, Tg, SENS_RES[0..1], SEL_RES, NFCIDLength, NFCID[...].
    // Adafruit's helper reads this response into pn532_packetbuffer and
    // copies only NFCID. Extract the real RF metadata from that same response.
    const uint8_t responseUidLength = pn532_packetbuffer[12];
    if (pn532_packetbuffer[7] != 1 ||
        responseUidLength != uidLength ||
        (uidLength != 4 && uidLength != 7 && uidLength != 10)) {
        return false;
    }

    target.uidLength = uidLength;
    for (uint8_t i = 0; i < uidLength; ++i) {
        target.uid[i] = uid[i];
        if (pn532_packetbuffer[13 + i] != uid[i]) {
            target = {};
            return false;
        }
    }
    target.atqa[0] = pn532_packetbuffer[9];
    target.atqa[1] = pn532_packetbuffer[10];
    target.sak = pn532_packetbuffer[11];
    return true;
}
