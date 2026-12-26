#include "Pn532Controller.h"
#ifndef PN532_IRQ_PIN
#define PN532_IRQ_PIN PB5
#endif
extern uint8_t pn532_packetbuffer[64];
// Adafruit_PN532 calls pinMode(reset, OUTPUT) unconditionally in its
// constructor, even when reset is the -1 sentinel. PB0 is a spare, unconnected
// GPIO used only as a harmless dummy reset output; do not wire it to the PN532.
Pn532Controller::Pn532Controller():nfc_(PN532_IRQ_PIN,PB0,&Wire){}
bool Pn532Controller::begin(){
 ready_=false; firmwareVersion_=0;
 Wire.begin(); Wire.setClock(100000);
 nfc_.begin();
 firmwareVersion_=nfc_.getFirmwareVersion();
 if(!firmwareVersion_) return false;
 if(!nfc_.SAMConfig()){firmwareVersion_=0;return false;}
 if(!nfc_.setPassiveActivationRetries(0x00)){firmwareVersion_=0;return false;}
 ready_=true; return true;
}
bool Pn532Controller::pollTypeA(Pn532Target& target,uint16_t timeoutMs){
 target={}; if(!ready_) return false;
 uint8_t uid[10]{}; uint8_t uidLength=0;
 if(!nfc_.readPassiveTargetID(PN532_MIFARE_ISO14443A,uid,&uidLength,timeoutMs)) return false;
 const uint8_t responseUidLength=pn532_packetbuffer[12];
 if(pn532_packetbuffer[7]!=1 || responseUidLength!=uidLength ||
    (uidLength!=4 && uidLength!=7)) return false;
 target.uidLength=uidLength;
 for(uint8_t i=0;i<uidLength;++i){
  target.uid[i]=uid[i];
  if(pn532_packetbuffer[13+i]!=uid[i]){target={};return false;}
 }
 target.atqa[0]=pn532_packetbuffer[9];
 target.atqa[1]=pn532_packetbuffer[10];
 target.sak=pn532_packetbuffer[11];
 return true;
}
bool Pn532Controller::exchangeApdu(const uint8_t* command,uint8_t commandLength,
                                    uint8_t* response,uint8_t& responseLength){
 responseLength=0;
 if(!ready_ || !command || !response || commandLength<4 || commandLength>62) return false;
 return nfc_.inDataExchange(const_cast<uint8_t*>(command),commandLength,response,&responseLength);
}