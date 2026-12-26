// Standalone hardware diagnostic. Build one of the *_diag_* PlatformIO
// environments. Normal USB CDC stays on Serial; PN532 UART uses Serial1.
#include <Arduino.h>
#include <Wire.h>
#include <Adafruit_PN532.h>

#ifndef PN532_DIAG_UART
#define PN532_DIAG_UART 0
#endif

static constexpr uint8_t RESET_DUMMY = PB0; // not connected to PN532
static constexpr uint8_t IRQ_UNUSED = PB5;
static uint32_t lastProbe = 0;
static uint32_t lastPoll = 0;
static Adafruit_PN532 *nfc = nullptr;

static void printVersion(uint32_t v) {
  if (!v) {
    Serial.println("RESULT: FAIL - GetFirmwareVersion returned 0");
    return;
  }
  Serial.print("RESULT: PASS - chip=0x");
  Serial.print((v >> 24) & 0xFF, HEX);
  Serial.print(" firmware=");
  Serial.print((v >> 16) & 0xFF);
  Serial.print('.');
  Serial.print((v >> 8) & 0xFF);
  Serial.print(" support=0x");
  Serial.println(v & 0xFF, HEX);
}

#if !PN532_DIAG_UART
static void scanI2c() {
  Serial.println("[I2C] Scanning 7-bit addresses...");
  uint8_t found = 0;
  for (uint8_t address = 1; address < 127; ++address) {
    Wire.beginTransmission(address);
    uint8_t error = Wire.endTransmission();
    if (error == 0) {
      Serial.print("[I2C] ACK at 0x");
      if (address < 16) Serial.print('0');
      Serial.println(address, HEX);
      ++found;
    }
  }
  if (!found) Serial.println("[I2C] No address ACK. Check power, GND, SDA/SCL, mode and pull-ups.");
  else if (found == 1) Serial.println("[I2C] One device found. PN532 default 7-bit address is 0x24.");
  else Serial.println("[I2C] Multiple devices found; identify which address is the PN532 (normally 0x24).");
}
#endif

void setup() {
  Serial.begin(115200);
  const uint32_t start = millis();
  while (!Serial && millis() - start < 3000) delay(10);
  Serial.println();
  Serial.println("=== PN532 HARDWARE DIAGNOSTIC ===");
  Serial.println("USB CDC = diagnostic console; keep this COM port open.");
#if PN532_DIAG_UART
  Serial.println("INTERFACE UNDER TEST: HSU UART, 115200 baud");
  Serial.println("Wire Blue Pill PA9/TX -> PN532 RX; PA10/RX <- PN532 TX; GND -> GND.");
  Serial1.begin(115200);
  nfc = new Adafruit_PN532(RESET_DUMMY, &Serial1);
#else
  Serial.println("INTERFACE UNDER TEST: I2C, 100 kHz");
  Serial.println("Wire PB7/SDA -> PN532 SDA; PB6/SCL -> PN532 SCL; common GND.");
  Wire.setSDA(PB7);
  Wire.setSCL(PB6);
  Wire.begin();
  Wire.setClock(100000);
  nfc = new Adafruit_PN532(IRQ_UNUSED, RESET_DUMMY, &Wire);
#endif
  Serial.println("[PN532] Calling begin()...");
  if (!nfc->begin()) Serial.println("[PN532] begin() FAILED");
  else Serial.println("[PN532] begin() returned; now sending GetFirmwareVersion.");
#if !PN532_DIAG_UART
  scanI2c();
#endif
  const uint32_t fw = nfc->getFirmwareVersion();
  printVersion(fw);
  if (!fw) {
    Serial.println("STOP: no valid PN532 firmware response. Do not test cards yet.");
    Serial.println("Check interface selection, wiring, power and module mode.");
    return;
  }
  Serial.println("[PN532] Sending SAMConfig...");
  if (nfc->SAMConfig()) Serial.println("[PN532] SAMConfig PASS");
  else Serial.println("[PN532] SAMConfig FAIL");
  Serial.println("[PN532] Starting repeated live firmware probes and Type-A polling.");
  lastProbe = millis();
  lastPoll = millis();
}

void loop() {
  if (!nfc) return;
  const uint32_t now = millis();
  if (now - lastProbe >= 3000) {
    lastProbe = now;
    Serial.println();
    Serial.println("[HEALTH] Fresh GetFirmwareVersion command:");
    printVersion(nfc->getFirmwareVersion());
  }
  if (now - lastPoll >= 700) {
    lastPoll = now;
    Serial.println("[RF] InListPassiveTarget poll...");
    if (nfc->inListPassiveTarget(500)) {
      extern uint8_t pn532_packetbuffer[64];
      const uint8_t frameLen = pn532_packetbuffer[3];
      Serial.print("[RF] TARGET RESPONSE frameLength=");
      Serial.print(frameLen);
      Serial.print(" raw=");
      for (uint8_t i = 0; i < frameLen + 5 && i < 64; ++i) {
        if (pn532_packetbuffer[i] < 16) Serial.print('0');
        Serial.print(pn532_packetbuffer[i], HEX);
        Serial.print(' ');
      }
      Serial.println();
    } else {
      Serial.println("[RF] No Type-A target (or command/transport timeout).");
    }
  }
}