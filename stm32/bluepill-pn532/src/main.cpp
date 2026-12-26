#include <Arduino.h>
#include <Wire.h>

#include "Pn532Controller.h"
#include "SerialProtocol.h"

namespace {
Pn532Controller pn532;
bool pn532Ready = false;
bool targetPresent = false;
Pn532Target lastTarget{};
uint8_t missedPolls = 0;
uint32_t lastProbeAt = 0;
uint32_t nextPollAt = 0;
uint16_t txSequence = 1;

void SendCapabilities(uint16_t sequence) {
    // Feature bits: bit 0 = NFC-A polling, bit 1 = UID/ATQA/SAK metadata.
    const uint8_t payload[] = {1, 1, 0x03, 0x00};
    Pn532Wire::Send(Serial, Pn532Wire::Type::Capabilities,
                    sequence, payload, sizeof(payload));
}

void SendDeviceInfo(uint16_t sequence) {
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

bool SameTarget(const Pn532Target& a, const Pn532Target& b) {
    if (a.uidLength != b.uidLength || a.sak != b.sak ||
        a.atqa[0] != b.atqa[0] || a.atqa[1] != b.atqa[1]) return false;
    for (uint8_t i = 0; i < a.uidLength; ++i)
        if (a.uid[i] != b.uid[i]) return false;
    return true;
}

void SendTarget(const Pn532Target& target) {
    // Payload: UID length, UID bytes, ATQA[0], ATQA[1], SAK.
    uint8_t payload[14]{};
    payload[0] = target.uidLength;
    for (uint8_t i = 0; i < target.uidLength; ++i) payload[1 + i] = target.uid[i];
    payload[1 + target.uidLength] = target.atqa[0];
    payload[2 + target.uidLength] = target.atqa[1];
    payload[3 + target.uidLength] = target.sak;
    Pn532Wire::Send(Serial, Pn532Wire::Type::TargetPresent,
                    txSequence++, payload, static_cast<uint16_t>(4 + target.uidLength));
}

void SendTargetLost() {
    Pn532Wire::Send(Serial, Pn532Wire::Type::TargetLost,
                    txSequence++, nullptr, 0);
}

void ProbePn532() {
    pn532Ready = pn532.begin();
    lastProbeAt = millis();
    targetPresent = false;
    missedPolls = 0;
    if (pn532Ready) {
        SendDeviceInfo(txSequence++);
    } else {
        const uint8_t error[] = {0x01}; // PN532 not detected or setup failed.
        Pn532Wire::Send(Serial, Pn532Wire::Type::Error,
                        txSequence++, error, sizeof(error));
    }
}

void HandleFrame(const Pn532Wire::Frame& frame) {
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

void PollCard() {
    Pn532Target target{};
    if (pn532.pollTypeA(target, 35)) {
        missedPolls = 0;
        if (!targetPresent || !SameTarget(target, lastTarget)) {
            lastTarget = target;
            targetPresent = true;
            SendTarget(target);
        }
        return;
    }

    if (targetPresent && ++missedPolls >= 3) {
        targetPresent = false;
        lastTarget = {};
        missedPolls = 0;
        SendTargetLost();
    }
}
}

void setup() {
    // USB CDC is the operational data link. Do not print text to this port.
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
    if (Pn532Wire::Receive(Serial, frame)) HandleFrame(frame);

    const uint32_t now = millis();
    if (!pn532Ready && static_cast<uint32_t>(now - lastProbeAt) >= 3000) {
        ProbePn532();
    } else if (pn532Ready && static_cast<int32_t>(now - nextPollAt) >= 0) {
        PollCard();
        nextPollAt = millis() + 100;
    }
}
