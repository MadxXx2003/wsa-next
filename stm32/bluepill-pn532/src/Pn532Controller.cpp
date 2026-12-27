#include "Pn532Controller.h"
#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif
extern uint8_t pn532_packetbuffer[128];
// Adafruit_PN532 calls pinMode(reset, OUTPUT) unconditionally in its
// constructor, even when the -1 sentinel is passed. PB0 is a spare, unconnected
// GPIO used only as a harmless dummy reset output; do not wire it to the PN532.
Pn532Controller::Pn532Controller():nfc_(PN532_IRQ_PIN,PB0,&Wire){}
bool Pn532Controller::begin(){
 ready_=false; firmwareVersion_=0;
 Wire.begin(); Wire.setClock(100000);
 if(!nfc_.begin()) return false;
 firmwareVersion_=nfc_.getFirmwareVersion();
 if(!firmwareVersion_) return false;
 if(!nfc_.SAMConfig()){firmwareVersion_=0;return false;}
 // Keep initialization identical to the known-good hardware diagnostic.
 // The optional RFConfiguration retry setting is deliberately omitted:
 // failure of that extra command must not mark a responding PN532 offline.
 ready_=true; return true;
}
bool Pn532Controller::checkConnection(){
 if(!ready_) return false;
 // This is a real PN532 command/response transaction over I2C, not a cached
 // status bit. A disconnected or unresponsive module returns zero.
 const uint32_t detected=nfc_.getFirmwareVersion();
 if(!detected){ready_=false;firmwareVersion_=0;return false;}
 firmwareVersion_=detected;
 return true;
}
bool Pn532Controller::pollAuto(Pn532Targets& targets,uint16_t timeoutMs){
 targets={}; if(!ready_) return false;
 // One native AutoPoll transaction covers generic Type-A/FeliCa/DEP, Type-B ISO-DEP and Jewel.
 // Generic passive poll types are intentional: 0x00 lets the PN532 distinguish
 // MIFARE (0x10), ISO14443-4A (0x20), and passive DEP (0x40) itself.
 // 0x01/0x02 similarly cover FeliCa and passive DEP at 212/424 kbps.
 // Do not poll 0x10 before 0x20: a dual-capable card would be claimed as MIFARE
 // before the PN532 performs the ISO14443-4 RATS/ATS activation.
 static const uint8_t targetTypes[]={0x00,0x23,0x03,0x01,0x02,0x04,0x80,0x81,0x82};
 static const uint8_t targetTypesWithoutB[]={0x00,0x01,0x02,0x04,0x80,0x81,0x82};
 bool commandRejected=false;
 if(!nfc_.inAutoPoll(targetTypes,static_cast<uint8_t>(sizeof(targetTypes)),timeoutMs,&commandRejected)){
  // Some PN532 revisions do not implement Type-B PCD polling. Retry the same
  // AutoPoll inventory without 0x23 only when the chip explicitly rejects the
  // command; transport failures/timeouts remain failures, not silent fallbacks.
  if(!commandRejected ||
     !nfc_.inAutoPoll(targetTypesWithoutB,
                      static_cast<uint8_t>(sizeof(targetTypesWithoutB)),timeoutMs)) return false;
 }

 const uint8_t frameLength=pn532_packetbuffer[3];
 const uint8_t reportedCount=pn532_packetbuffer[7];
 if(frameLength<3 || frameLength>123 || reportedCount>kPn532MaxAutoPollTargets) return false;
 const size_t dataEnd=static_cast<size_t>(frameLength)+5u;
 size_t offset=8;
 for(uint8_t index=0;index<reportedCount;++index){
  if(offset+2>dataEnd) return false;
  Pn532Target target{};
  target.pollType=pn532_packetbuffer[offset++];
  target.rawLength=pn532_packetbuffer[offset++];
  if(target.rawLength==0 || target.rawLength>kPn532MaxAutoPollRecord ||
     offset+target.rawLength>dataEnd) return false;
  for(uint8_t i=0;i<target.rawLength;++i) target.rawData[i]=pn532_packetbuffer[offset++];

  // Type B prepends ATTRIB_RES length before Tg; all other passive records
  // begin with Tg. Keep the entire record unchanged after extracting identity.
  if(target.pollType==0x23){
   // PN532 Type-B TargetData: Tg, 12-byte ATQB, ATTRIB_RES length, ATTRIB_RES.
   if(target.rawLength<14) return false;
   const uint8_t attribLength=target.rawData[13];
   if(static_cast<size_t>(14u+attribLength)!=target.rawLength) return false;
   target.targetNumber=target.rawData[0];
  }else{
   target.targetNumber=target.rawData[0];
  }
  if(target.targetNumber==0 || target.targetNumber>2) return false;

  // Validate record envelopes, but do not reject a future poll type merely
  // because this firmware does not yet know how to interpret its payload.
  if(target.pollType==0x10 || target.pollType==0x20 || target.pollType==0x40){
   if(target.rawLength<5 || target.rawData[4]==0 ||
      static_cast<size_t>(5u+target.rawData[4])>target.rawLength) return false;
  }else if(target.pollType==0x11 || target.pollType==0x12 ||
           target.pollType==0x41 || target.pollType==0x42){
   const uint8_t polLength=target.rawData[1];
   if(target.rawLength<19 || (polLength!=18 && polLength!=20) ||
      target.rawData[2]!=0x01 ||
      static_cast<size_t>(1u+polLength)>target.rawLength) return false;
   if((target.pollType==0x11 || target.pollType==0x12) &&
      static_cast<size_t>(1u+polLength)!=target.rawLength) return false;
  }else if(target.pollType==0x04){
   if(target.rawLength!=7) return false;
  }
  for(uint8_t previous=0;previous<index;++previous)
   if(targets.items[previous].targetNumber==target.targetNumber) return false;
  targets.items[index]=target;
 }
 if(offset!=dataEnd) return false;
 targets.count=reportedCount;
 return true;
}
bool Pn532Controller::exchangeApdu(uint8_t targetNumber,const uint8_t* command,uint8_t commandLength,
                                    uint8_t* response,uint8_t& responseLength){
 responseLength=255; // maximum capacity of the caller's response buffer
 if(!ready_ || targetNumber==0 || targetNumber>2 ||
    (!command && commandLength!=0) || !response || commandLength>62 ||
    (commandLength!=0 && commandLength<4)) return false;
 // Adafruit_PN532::inDataExchange supports a zero-length data field; this is
 // required for Android's ISO-DEP I_BLOCK presence-check algorithm.
 static uint8_t emptyCommand=0;
 uint8_t* data=commandLength?const_cast<uint8_t*>(command):&emptyCommand;
 return nfc_.inDataExchange(data,commandLength,response,&responseLength,targetNumber);
}
