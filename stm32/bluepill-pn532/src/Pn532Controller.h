#pragma once
#include <Arduino.h>
#include <Adafruit_PN532.h>

constexpr uint8_t kPn532MaxAutoPollTargets = 2;
constexpr uint8_t kPn532MaxAutoPollRecord = 64;

// AutoPollTargetData is retained byte-for-byte; it is not normalized into
// synthetic Type-A UID/SAK/ATS fields.
struct Pn532Target {
 uint8_t targetNumber=0;
 uint8_t pollType=0;
 uint8_t rawLength=0;
 uint8_t rawData[kPn532MaxAutoPollRecord]{};
};
struct Pn532Targets {
 Pn532Target items[kPn532MaxAutoPollTargets]{};
 uint8_t count=0;
};

class Pn532Controller {
public:
 Pn532Controller();
 bool begin();
 bool checkConnection();
 bool ready() const{return ready_;}
 uint32_t firmwareVersion() const{return firmwareVersion_;}
 uint8_t chipVersion() const{return static_cast<uint8_t>(firmwareVersion_>>24);}
 uint8_t firmwareMajor() const{return static_cast<uint8_t>(firmwareVersion_>>16);}
 uint8_t firmwareMinor() const{return static_cast<uint8_t>(firmwareVersion_>>8);}
 uint8_t supportFlags() const{return static_cast<uint8_t>(firmwareVersion_);}
 // Generic Type-A/FeliCa/DEP, Type-B ISO-DEP and Jewel poll families. PN532
 // InAutoPoll returns as soon as a poll family finds targets; this is not a
 // simultaneous cross-technology inventory.
 // A valid zero-target response returns true with targets.count == 0.
 bool pollAuto(Pn532Targets& targets,const uint8_t* targetTypes,const uint8_t* frequencies,
               uint8_t targetTypeCount,bool& performed,uint16_t timeoutMs=1800);
 void resetPollSchedule(){pollRound_=0;}
 bool exchangeApdu(uint8_t targetNumber,const uint8_t* command,uint8_t commandLength,uint8_t* response,uint8_t& responseLength);
 bool exchangeFrame(uint8_t targetNumber,uint8_t pollType,const uint8_t* frame,uint8_t frameLength,uint8_t* response,uint8_t& responseLength);
 bool activateNfcDep(uint8_t targetNumber,uint8_t pollType,const uint8_t* nfcid1,uint8_t uidLength,
                     const uint8_t* generalBytes,uint8_t generalBytesLength,
                     uint8_t* atrResponse,uint8_t& atrResponseLength);
 bool exchangeNfcDep(const uint8_t* data,uint8_t dataLength,uint8_t* response,uint8_t& responseLength);
 bool releaseNfcDep();
 bool controlTarget(uint8_t targetNumber,uint8_t operation,uint8_t* failureCode=nullptr);
 bool nfcDepActive() const{return depActive_;}
private:
 Adafruit_PN532 nfc_;
 bool ready_=false;
 bool depActive_=false;
 uint32_t firmwareVersion_=0;
 uint16_t pollRound_=0;
};
