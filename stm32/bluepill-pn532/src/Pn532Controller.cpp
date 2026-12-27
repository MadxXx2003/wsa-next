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
bool Pn532Controller::pollTypeA(Pn532Targets& targets,uint16_t timeoutMs){
 targets={}; if(!ready_) return false;
 // InListPassiveTarget asks the PN532 to initialize up to two real Type-A
 // targets. Parse every returned target; never synthesize discovery endpoints.
 if(!nfc_.inListPassiveTarget(timeoutMs)) return false;
 const uint8_t frameLength=pn532_packetbuffer[3];
 const uint8_t reportedCount=pn532_packetbuffer[7];
 if(frameLength<4 || frameLength>123 || reportedCount==0 || reportedCount>2) return false;
 const size_t dataEnd=static_cast<size_t>(frameLength)+5u;
 size_t offset=8;
 for(uint8_t index=0;index<reportedCount;++index){
  if(offset+5>dataEnd) return false;
  Pn532Target target{};
  target.targetNumber=pn532_packetbuffer[offset++];
  if(target.targetNumber==0 || target.targetNumber>2) return false;
  target.atqa[0]=pn532_packetbuffer[offset++];
  target.atqa[1]=pn532_packetbuffer[offset++];
  target.sak=pn532_packetbuffer[offset++];
  target.uidLength=pn532_packetbuffer[offset++];
  if(target.uidLength!=4 && target.uidLength!=7 && target.uidLength!=10) return false;
  if(offset+target.uidLength>dataEnd) return false;
  for(uint8_t i=0;i<target.uidLength;++i) target.uid[i]=pn532_packetbuffer[offset++];
  // ISO-DEP targets include TL followed by ATS. TL includes itself; NCI uses
  // ATS response parameters beginning at T0, with TL omitted.
  if((target.sak&0x20)!=0){
   if(offset>=dataEnd) return false;
   const uint8_t tl=pn532_packetbuffer[offset++];
   if(tl<2 || tl>21 || offset+(tl-1)>dataEnd) return false;
   target.atsLength=static_cast<uint8_t>(tl-1);
   for(uint8_t i=0;i<target.atsLength;++i) target.ats[i]=pn532_packetbuffer[offset++];
  }
  targets.items[index]=target;
 }
 if(offset!=dataEnd) return false;
 targets.count=reportedCount;
 return true;
}
bool Pn532Controller::exchangeApdu(uint8_t targetNumber,const uint8_t* command,uint8_t commandLength,
                                    uint8_t* response,uint8_t& responseLength){
 responseLength=255; // maximum capacity of the caller's response buffer
 if(!ready_ || targetNumber==0 || targetNumber>2 || !command || !response || commandLength<4 || commandLength>62) return false;
 return nfc_.inDataExchange(const_cast<uint8_t*>(command),commandLength,response,&responseLength,targetNumber);
}
