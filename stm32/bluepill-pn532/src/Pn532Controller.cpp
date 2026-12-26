#include "Pn532Controller.h"
#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif
extern uint8_t pn532_packetbuffer[64];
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
bool Pn532Controller::pollTypeA(Pn532Target& target,uint16_t timeoutMs){
 target={}; if(!ready_) return false;
 // inListPassiveTarget reads the complete PN532 response into the public
 // packet buffer (readPassiveTargetID only reads 20 bytes and truncates ATS).
 if(!nfc_.inListPassiveTarget(timeoutMs)) return false;
 const uint8_t frameLength=pn532_packetbuffer[3];
 if(frameLength<10 || frameLength>57 || pn532_packetbuffer[7]!=1) return false;
 const uint8_t uidLength=pn532_packetbuffer[12];
 if(uidLength!=4 && uidLength!=7 && uidLength!=10) return false;
 const size_t uidEnd=13u+uidLength;
 const size_t dataEnd=static_cast<size_t>(frameLength)+5u;
 if(uidEnd>dataEnd) return false;
 target.uidLength=uidLength;
 for(uint8_t i=0;i<uidLength;++i) target.uid[i]=pn532_packetbuffer[13+i];
 target.atqa[0]=pn532_packetbuffer[9]; target.atqa[1]=pn532_packetbuffer[10];
 target.sak=pn532_packetbuffer[11];
 // For ISO-DEP cards the optional trailing field is TL followed by ATS bytes.
 // NCI wants the ATS response parameters beginning at T0, without TL.
 if((target.sak&0x20)!=0 && uidEnd<dataEnd){
  const uint8_t tl=pn532_packetbuffer[uidEnd];
  if(tl>=2 && tl<=21 && uidEnd+tl<=dataEnd){
   target.atsLength=static_cast<uint8_t>(tl-1);
   for(uint8_t i=0;i<target.atsLength;++i) target.ats[i]=pn532_packetbuffer[uidEnd+1+i];
  }
 }
 return true;
}
bool Pn532Controller::exchangeApdu(const uint8_t* command,uint8_t commandLength,
                                    uint8_t* response,uint8_t& responseLength){
 responseLength=255; // maximum capacity of the caller's response buffer
 if(!ready_ || !command || !response || commandLength<4 || commandLength>62) return false;
 return nfc_.inDataExchange(const_cast<uint8_t*>(command),commandLength,response,&responseLength);
}
