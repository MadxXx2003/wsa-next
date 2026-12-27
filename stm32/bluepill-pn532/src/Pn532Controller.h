#pragma once
#include <Arduino.h>
#include <Adafruit_PN532.h>
struct Pn532Target { uint8_t targetNumber=0; uint8_t uid[10]{}; uint8_t uidLength=0; uint8_t atqa[2]{}; uint8_t sak=0; uint8_t ats[20]{}; uint8_t atsLength=0; };\nstruct Pn532Targets { Pn532Target items[2]{}; uint8_t count=0; };
class Pn532Controller {
public:
 Pn532Controller();
 bool begin();
 // Issue a fresh GetFirmwareVersion command; do not trust the cached startup state.
 bool checkConnection();
 bool ready() const{return ready_;}
 uint32_t firmwareVersion() const{return firmwareVersion_;}
 uint8_t chipVersion() const{return static_cast<uint8_t>(firmwareVersion_>>24);}
 uint8_t firmwareMajor() const{return static_cast<uint8_t>(firmwareVersion_>>16);}
 uint8_t firmwareMinor() const{return static_cast<uint8_t>(firmwareVersion_>>8);}
 uint8_t supportFlags() const{return static_cast<uint8_t>(firmwareVersion_);}
 bool pollTypeA(Pn532Targets& targets,uint16_t timeoutMs=500);
 bool exchangeApdu(uint8_t targetNumber,const uint8_t* command,uint8_t commandLength,uint8_t* response,uint8_t& responseLength);
private:
 Adafruit_PN532 nfc_;
 bool ready_=false;
 uint32_t firmwareVersion_=0;
};