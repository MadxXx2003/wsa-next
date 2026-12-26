#include <Arduino.h>
#include <Wire.h>
#include "Pn532Controller.h"
#include "SerialProtocol.h"
namespace {
Pn532Controller pn532;
bool pn532Ready=false,targetPresent=false;
Pn532Target lastTarget{};
uint8_t missedPolls=0;
uint32_t lastProbeAt=0,nextPollAt=0,nextHealthCheckAt=0;
uint16_t txSequence=1;
void SendCapabilities(uint16_t seq){const uint8_t p[]={1,1,0x07,0x00};Pn532Wire::Send(Serial,Pn532Wire::Type::Capabilities,seq,p,sizeof(p));}
void SendDeviceInfo(uint16_t seq){
 const uint32_t v=pn532.firmwareVersion();
 const uint8_t p[]={static_cast<uint8_t>(pn532.ready()?0:1),static_cast<uint8_t>(v>>24),static_cast<uint8_t>(v>>16),static_cast<uint8_t>(v>>8),static_cast<uint8_t>(v)};
 Pn532Wire::Send(Serial,Pn532Wire::Type::DeviceInfo,seq,p,sizeof(p));
}
bool SameTarget(const Pn532Target&a,const Pn532Target&b){
 if(a.uidLength!=b.uidLength||a.sak!=b.sak||a.atqa[0]!=b.atqa[0]||a.atqa[1]!=b.atqa[1]||a.atsLength!=b.atsLength)return false;
 for(uint8_t i=0;i<a.uidLength;++i)if(a.uid[i]!=b.uid[i])return false;
 for(uint8_t i=0;i<a.atsLength;++i)if(a.ats[i]!=b.ats[i])return false;
 return true;
}
void SendTarget(const Pn532Target&t){
 uint8_t p[40]{};p[0]=t.uidLength;
 for(uint8_t i=0;i<t.uidLength;++i)p[1+i]=t.uid[i];
 p[1+t.uidLength]=t.atqa[0];p[2+t.uidLength]=t.atqa[1];p[3+t.uidLength]=t.sak;p[4+t.uidLength]=t.atsLength;
 for(uint8_t i=0;i<t.atsLength;++i)p[5+t.uidLength+i]=t.ats[i];
 Pn532Wire::Send(Serial,Pn532Wire::Type::TargetPresent,txSequence++,p,static_cast<uint16_t>(5+t.uidLength+t.atsLength));
}
void SendLost(){Pn532Wire::Send(Serial,Pn532Wire::Type::TargetLost,txSequence++,nullptr,0);}
void Probe(){
 pn532Ready=pn532.begin();lastProbeAt=millis();nextHealthCheckAt=lastProbeAt+2000;
 targetPresent=false;lastTarget={};missedPolls=0;
 if(pn532Ready)SendDeviceInfo(txSequence++);
 else {const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,txSequence++,e,1);}
}
void Handle(const Pn532Wire::Frame&f){
 switch(f.type){
 case Pn532Wire::Type::Hello:SendCapabilities(f.sequence);SendDeviceInfo(f.sequence);if(targetPresent)SendTarget(lastTarget);break;
 case Pn532Wire::Type::Ping:Pn532Wire::Send(Serial,Pn532Wire::Type::Pong,f.sequence,f.payload,f.length);break;
 case Pn532Wire::Type::ApduRequest:{
  // One short APDU per PN532 InDataExchange command. Response: status byte,
  // then response APDU bytes. The PN532/Adafruit API has an 8-bit length.
  if(!pn532Ready||!targetPresent||f.length<4||f.length>62){
   const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::ApduResponse,f.sequence,e,1);break;
  }
  uint8_t response[255]{};uint8_t responseLength=0;
  const bool ok=pn532.exchangeApdu(f.payload,static_cast<uint8_t>(f.length),response,responseLength);
  uint8_t payload[256]{};payload[0]=ok?0:1;
  for(uint8_t i=0;ok&&i<responseLength;++i)payload[1+i]=response[i];
  Pn532Wire::Send(Serial,Pn532Wire::Type::ApduResponse,f.sequence,payload,static_cast<uint16_t>(1+(ok?responseLength:0)));
  break;
 }
 default:{const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,txSequence++,e,1);break;}
 }
}
void PollCard(){
 Pn532Target t{};
 if(pn532.pollTypeA(t,500)){
  missedPolls=0;
  if(!targetPresent||!SameTarget(t,lastTarget)){lastTarget=t;targetPresent=true;SendTarget(t);}
  return;
 }
 if(targetPresent&&++missedPolls>=3){targetPresent=false;lastTarget={};missedPolls=0;SendLost();}
}
}
void setup(){
 Serial.begin(115200);const uint32_t start=millis();
 while(!Serial&&static_cast<uint32_t>(millis()-start)<2500)delay(10);
 Wire.setSDA(PB7);Wire.setSCL(PB6);Probe();
}
void loop(){
 Pn532Wire::Frame f;
 if(Pn532Wire::Receive(Serial,f))Handle(f);
 uint32_t now=millis();
 if(pn532Ready&&static_cast<int32_t>(now-nextHealthCheckAt)>=0){
  nextHealthCheckAt=now+2000;
  if(!pn532.checkConnection()){
   pn532Ready=false;lastProbeAt=now;
   if(targetPresent)SendLost();
   targetPresent=false;lastTarget={};missedPolls=0;
   // Report the loss immediately; subsequent HELLOs also receive not-ready.
   SendDeviceInfo(txSequence++);
  }
 }
 now=millis();
 if(!pn532Ready&&static_cast<uint32_t>(now-lastProbeAt)>=3000)Probe();
 else if(pn532Ready&&static_cast<int32_t>(now-nextPollAt)>=0){PollCard();nextPollAt=millis()+100;}
}