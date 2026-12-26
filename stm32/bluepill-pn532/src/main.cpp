#include <Arduino.h>
#include <Wire.h>

#include "Pn532Controller.h"
#include "SerialProtocol.h"

namespace {
Pn532Controller pn532;
bool pn532Ready = false;
uint32_t lastProbeAt = 0;
uint16_t txSequence = 1;

void SendCapabilities(uint16_t sequence) {
    // Payload: protocol version, board family, feature bitmap (LE).
    const uint8_t payload[] = {1, 1, 0x01, 0x00};
    Pn532Wire::Send(Serial, Pn532Wire::Type::Capabilities,
                    sequence, payload, sizeof(payload));
}

void SendDeviceInfo(uint16_t sequence) {
    // Payload: status, chip, firmware major, firmware minor, support flags.
    const uint32_t version = pn532.firmwareVersion();
    const uint8_t payload[] = {
        static_cast<uint8_t>(pn532.ready() ? 0 : 1),
        static_cast<uint8_t>(version >> 24),
        static_cast<uint8_t>(version >> 16),
        static_cast<uint8_t>(version >> 8),
        static_cast<uint8_t>(version)
    };
    Pn532Wire::Send(Serial, Pn532Wire::Type::DeviceInfo,
                    sequence, payload, sizeof(payload));
}

void ProbePn532() {
    pn532Ready = pn532.begin();
    lastProbeAt = millis();
    if (pn532Ready) {
        SendDeviceInfo(txSequence++);
    } else {
        const uint8_t error[] = {0x01}; // PN532 not detected or SAM setup failed.
        Pn532Wire::Send(Serial, Pn532Wire::Type::Error,
                        txSequence++, error, sizeof(error));
    }
}
}

void setup() {
    // USB CDC is the operational data link. Do not print text to this port:
    // every byte belongs to the binary PN32 framed protocol.
    Serial.begin(115200);
    const uint32_t start = millis();
    while (!Serial && static_cast<uint32_t>(millis() - start) < 2500) {
        delay(10);
    }

    Wire.setSDA(PB7);
    Wire.setSCL(PB6);
    ProbePn532();
}

void loop() {
    Pn532Wire::Frame frame;
    if (Pn532Wire::Receive(Serial, frame)) {
        switch (frame.type) {
        case Pn532Wire::Type::Hello:
            SendCapabilities(frame.sequence);
            SendDeviceInfo(frame.sequence);
            break;
        case Pn532Wire::Type::Ping:
            Pn532Wire::Send(Serial, Pn532Wire::Type::Pong,
                            frame.sequence, frame.payload, frame.length);
            break;
        default: {
            const uint8_t error[] = {0x02}; // Unsupported command.
            Pn532Wire::Send(Serial, Pn532Wire::Type::Error,
                            frame.sequence, error, sizeof(error));
            break;
        }
        }
    }

    if (!pn532Ready && static_cast<uint32_t>(millis() - lastProbeAt) >= 3000) {
        ProbePn532();
    }
}
