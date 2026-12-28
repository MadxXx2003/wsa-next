#include "Pn532Controller.h"
#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif
extern uint8_t pn532_packetbuffer[];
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
bool Pn532Controller::pollAuto(Pn532Targets& targets,const uint8_t* targetTypes,
                                  const uint8_t* frequencies,uint8_t targetTypeCount,
                                  bool& performed,uint16_t timeoutMs){
 targets={};performed=false;if(!ready_)return false;
 if(!targetTypes||!frequencies||targetTypeCount==0||targetTypeCount>15)return false;
 // NCI discovery frequency is "every Nth discovery period". One firmware
 // discovery period is one scheduling round; each due set is sent as a real
 // PN532 InAutoPoll list. A skipped round is not an empty RF observation.
 ++pollRound_;
 uint8_t dueTypes[15]{};uint8_t dueCount=0;
 for(uint8_t i=0;i<targetTypeCount;++i){
  if(frequencies[i]<1||frequencies[i]>10)return false;
  if((pollRound_%frequencies[i])==0)dueTypes[dueCount++]=targetTypes[i];
 }
 if(dueCount==0)return true;
 performed=true;
 // The PN532 owns technology-specific activation and returns raw records.
 // Keep explicit ISO14443-4A (0x20) first so PN532 performs RATS/ATS.
 // Generic Type-A (0x00) is the fallback; AutoPoll reports the resolved
 // target type (for example 0x10 for MIFARE-family cards). The HAL exposes a
 // 0x10 result only when SAK bit 0x20 and a genuine ATS prove ISO-DEP.
 bool commandRejected=false;
 if(!nfc_.inAutoPoll(dueTypes,dueCount,timeoutMs,&commandRejected)){
  // PN532 revisions differ in which passive-B poll type they accept. Remove
  // one B variant at a time, and retry only after an explicit command reject;
  // transport timeouts are never hidden by a fallback poll.
  if(!commandRejected)return false;
  bool retried=false;
  const uint8_t excludedTypes[2]={0x03,0x23};
  for(uint8_t excluded:excludedTypes){
   uint8_t retryTypes[15]{};uint8_t retryCount=0;
   for(uint8_t i=0;i<dueCount;++i)
    if(dueTypes[i]!=excluded)retryTypes[retryCount++]=dueTypes[i];
   if(retryCount==0||retryCount==dueCount)continue;
   bool retryRejected=false;
   if(nfc_.inAutoPoll(retryTypes,retryCount,timeoutMs,&retryRejected)){
    retried=true;break;
   }
   if(!retryRejected)return false;
  }
  if(!retried){
   uint8_t withoutB[15]{};uint8_t withoutBCount=0;
   for(uint8_t i=0;i<dueCount;++i)
    if(dueTypes[i]!=0x03&&dueTypes[i]!=0x23)withoutB[withoutBCount++]=dueTypes[i];
   if(withoutBCount==0)return false;
   bool retryRejected=false;
   if(!nfc_.inAutoPoll(withoutB,withoutBCount,timeoutMs,&retryRejected))return false;
  }
 }
 const uint8_t frameLength=pn532_packetbuffer[3];
 const uint8_t reportedCount=pn532_packetbuffer[7];
 if(frameLength<3||frameLength>123||reportedCount>kPn532MaxAutoPollTargets)return false;
 const size_t dataEnd=static_cast<size_t>(frameLength)+5u;
 size_t offset=8;
 for(uint8_t index=0;index<reportedCount;++index){
  if(offset+2>dataEnd)return false;
  Pn532Target target{};
  target.pollType=pn532_packetbuffer[offset++];
  target.rawLength=pn532_packetbuffer[offset++];
  if(target.rawLength==0||target.rawLength>kPn532MaxAutoPollRecord||
     offset+target.rawLength>dataEnd)return false;
  for(uint8_t i=0;i<target.rawLength;++i)target.rawData[i]=pn532_packetbuffer[offset++];
  if(target.pollType==0x23){
   if(target.rawLength<14)return false;
   const uint8_t attribLength=target.rawData[13];
   if(static_cast<size_t>(14u+attribLength)!=target.rawLength)return false;
   target.targetNumber=target.rawData[0];
  }else{
   target.targetNumber=target.rawData[0];
  }
  if(target.targetNumber==0||target.targetNumber>2)return false;
  if(target.pollType==0x03){
   if(target.rawLength<14||target.rawData[13]+14u!=target.rawLength)return false;
  }else if(target.pollType==0x10||target.pollType==0x20||target.pollType==0x40){
   if(target.rawLength<5||target.rawData[4]==0||
      static_cast<size_t>(5u+target.rawData[4])>target.rawLength)return false;
  }else if(target.pollType==0x11||target.pollType==0x12||
           target.pollType==0x41||target.pollType==0x42){
   const uint8_t polLength=target.rawData[1];
   if(target.rawLength<19||(polLength!=18&&polLength!=20)||
      target.rawData[2]!=0x01||
      static_cast<size_t>(1u+polLength)>target.rawLength)return false;
   if((target.pollType==0x11||target.pollType==0x12)&&
      static_cast<size_t>(1u+polLength)!=target.rawLength)return false;
  }else if(target.pollType==0x04){
   if(target.rawLength!=7)return false;
  }
  for(uint8_t previous=0;previous<index;++previous)
   if(targets.items[previous].targetNumber==target.targetNumber)return false;
  targets.items[index]=target;
 }
 if(offset!=dataEnd)return false;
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

bool Pn532Controller::activateNfcDep(uint8_t targetNumber,uint8_t pollType,
                                      const uint8_t* nfcid1,uint8_t uidLength,
                                      const uint8_t* generalBytes,uint8_t generalBytesLength,
                                      uint8_t* atrResponse,uint8_t& atrResponseLength){
 if(!ready_||depActive_||targetNumber==0||targetNumber>2||!atrResponse)return false;
 uint8_t baudRate=0;
 uint8_t passiveData[5]{};
 const uint8_t* passiveDataPtr=nullptr;
 uint8_t passiveDataLength=0;
 if(pollType==0x40){
  // Passive NFC-A DEP activation is bound to the selected four-byte NFCID1.
  if(!nfcid1||uidLength!=4)return false;
  for(uint8_t i=0;i<4;++i)passiveData[i]=nfcid1[i];
  passiveDataPtr=passiveData;passiveDataLength=4;baudRate=0;
 }else if(pollType==0x41||pollType==0x42){
  // SENSF_REQ: command=Polling, system code=FFFF (any), RC=0, TSN=0.
  // The caller guarantees that this is the only F-DEP candidate in inventory,
  // because the PN532 InJumpForDEP API cannot select NFCID2 directly.
  passiveData[0]=0x00;passiveData[1]=0xFF;passiveData[2]=0xFF;
  passiveData[3]=0x00;passiveData[4]=0x00;
  passiveDataPtr=passiveData;passiveDataLength=5;
  baudRate=pollType==0x42?2:1;
 }else return false;
 if(!nfc_.inJumpForDEP(baudRate,passiveDataPtr,passiveDataLength,
                       generalBytes,generalBytesLength,
                       atrResponse,&atrResponseLength,1800))return false;
 depActive_=true;
 return true;
}

bool Pn532Controller::exchangeNfcDep(const uint8_t* data,uint8_t dataLength,
                                     uint8_t* response,uint8_t& responseLength){
 if(!ready_||!depActive_||!data||dataLength==0||dataLength>252||!response)return false;
 return nfc_.inDataExchange(const_cast<uint8_t*>(data),dataLength,
                            response,&responseLength,1);
}

bool Pn532Controller::controlTarget(uint8_t targetNumber,uint8_t operation,uint8_t* failureCode){
 if(failureCode)*failureCode=0;
 if(!ready_){if(failureCode)*failureCode=6;return false;}
 if(targetNumber>2||(targetNumber==0&&operation!=0)||operation>4){if(failureCode)*failureCode=1;return false;}
 // Operation 4 reselects one retained target. InRelease Tg=0 is the PN532
 // specified all-target cleanup used during NCI reset/stop-discovery.
 bool ok=false;
 if(operation==4)ok=nfc_.inSelect(targetNumber,1000,failureCode);
 else if(operation==1||operation==2)ok=nfc_.inDeselect(targetNumber,1000,failureCode);
 else ok=nfc_.inRelease(targetNumber,1000,failureCode);
 if(ok)depActive_=false;
 else if(failureCode&&*failureCode==0)*failureCode=4;
 return ok;
}

bool Pn532Controller::releaseNfcDep(){
 if(!ready_||!depActive_)return false;
 if(!nfc_.inRelease(1,1000))return false;
 depActive_=false;
 return true;
}

bool Pn532Controller::exchangeFrame(uint8_t targetNumber,uint8_t pollType,
                                    const uint8_t* frame,uint8_t frameLength,
                                    uint8_t* response,uint8_t& responseLength){
 responseLength=255;
 if(!ready_||depActive_||targetNumber==0||targetNumber>2||!frame||frameLength==0||
    frameLength>62||!response)return false;
 if(pollType==0x04){
  // UM0701-02 defines the Jewel command set accepted by InDataExchange:
  // RALL, READ, RSEG, WRITE-NE, WRITE-NE8, WRITE-E, WRITE-E8, and RID.
  // These commands are forwarded byte-for-byte; proprietary bit framing is
  // not claimed by this transport.
  const uint8_t opcode=frame[0];
  if(opcode!=0x00&&opcode!=0x01&&opcode!=0x10&&opcode!=0x1A&&
     opcode!=0x1C&&opcode!=0x53&&opcode!=0x55&&opcode!=0x72)return false;
 }else if(pollType!=0x03&&pollType!=0x10&&pollType!=0x11&&pollType!=0x12){
  return false;
 }
 // Type-1 and Type-2 Frame-interface commands are not ISO-DEP APDUs.
 return nfc_.inDataExchange(const_cast<uint8_t*>(frame),frameLength,
                            response,&responseLength,targetNumber);
}
