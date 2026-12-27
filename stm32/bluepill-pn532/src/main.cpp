#include <Arduino.h>
#include <Wire.h>
#include "Pn532Controller.h"
#include "SerialProtocol.h"

namespace {
Pn532Controller pn532;
bool pn532Ready=false,targetsPresent=false,pollEnabled=true;
Pn532Targets lastTargets{};
uint8_t missedPolls=0;
uint32_t lastProbeAt=0,nextPollAt=0,nextHealthCheckAt=0;
uint16_t txSequence=1;

void SendCapabilities(uint16_t seq){
 const uint8_t p[]={1,1,0x07,0x00};
 Pn532Wire::Send(Serial,Pn532Wire::Type::Capabilities,seq,p,sizeof(p));
}
void SendDeviceInfo(uint16_t seq){
 const uint32_t v=pn532.firmwareVersion();
 const uint8_t p[]={static_cast<uint8_t>(pn532.ready()?0:1),
  static_cast<uint8_t>(v>>24),static_cast<uint8_t>(v>>16),
  static_cast<uint8_t>(v>>8),static_cast<uint8_t>(v)};
 Pn532Wire::Send(Serial,Pn532Wire::Type::DeviceInfo,seq,p,sizeof(p));
}
bool SameTarget(const Pn532Target&a,const Pn532Target&b){
 if(a.targetNumber!=b.targetNumber||a.uidLength!=b.uidLength||a.sak!=b.sak||
    a.atqa[0]!=b.atqa[0]||a.atqa[1]!=b.atqa[1]||a.atsLength!=b.atsLength)return false;
 for(uint8_t i=0;i<a.uidLength;++i)if(a.uid[i]!=b.uid[i])return false;
 for(uint8_t i=0;i<a.atsLength;++i)if(a.ats[i]!=b.ats[i])return false;
 return true;
}
bool SameTargets(const Pn532Targets&a,const Pn532Targets&b){
 if(a.count!=b.count)return false;
 for(uint8_t i=0;i<a.count;++i)if(!SameTarget(a.items[i],b.items[i]))return false;
 return true;
}
void SendTargets(const Pn532Targets& targets){
 // Version 2 inventory: version, count, then Tg/UID/ATQA/SAK/ATS records.
 uint8_t p[96]{};size_t off=0;
 p[off++]=2;p[off++]=targets.count;
 for(uint8_t n=0;n<targets.count;++n){
  const Pn532Target&t=targets.items[n];
  p[off++]=t.targetNumber;p[off++]=t.uidLength;
  for(uint8_t i=0;i<t.uidLength;++i)p[off++]=t.uid[i];
  p[off++]=t.atqa[0];p[off++]=t.atqa[1];p[off++]=t.sak;p[off++]=t.atsLength;
  for(uint8_t i=0;i<t.atsLength;++i)p[off++]=t.ats[i];
 }
 Pn532Wire::Send(Serial,Pn532Wire::Type::TargetPresent,txSequence++,p,static_cast<uint16_t>(off));
}
void SendLost(){Pn532Wire::Send(Serial,Pn532Wire::Type::TargetLost,txSequence++,nullptr,0);}
void Probe(){
 pn532Ready=pn532.begin();lastProbeAt=millis();nextHealthCheckAt=lastProbeAt+3000;
 targetsPresent=false;lastTargets={};missedPolls=0;pollEnabled=true;
 if(pn532Ready)SendDeviceInfo(txSequence++);
 else {const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,txSequence++,e,1);}
}
void Handle(const Pn532Wire::Frame&f){
 switch(f.type){
 case Pn532Wire::Type::Hello:
  SendCapabilities(f.sequence);SendDeviceInfo(f.sequence);
  if(targetsPresent)SendTargets(lastTargets);
  break;
 case Pn532Wire::Type::Ping:
  Pn532Wire::Send(Serial,Pn532Wire::Type::Pong,f.sequence,f.payload,f.length);
  break;
 case Pn532Wire::Type::PollControl:{
  if(f.length!=1||f.payload[0]>1){const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,f.sequence,e,1);break;}
  const bool enable=f.payload[0]!=0;
  if(enable&&!pollEnabled){
   if(targetsPresent)SendLost();
   targetsPresent=false;lastTargets={};missedPolls=0;pollEnabled=true;nextPollAt=millis();
  }else if(!enable){pollEnabled=false;}
  const uint8_t ack[]={static_cast<uint8_t>(pollEnabled?1:0)};
  Pn532Wire::Send(Serial,Pn532Wire::Type::PollControlAck,f.sequence,ack,1);
  break;
 }
 case Pn532Wire::Type::ApduRequest:{
  // Payload: PN532 Tg followed by one short APDU.
  if(!pn532Ready||!targetsPresent||f.length<5||f.length>63||f.payload[0]==0||f.payload[0]>2){
   const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::ApduResponse,f.sequence,e,1);break;
  }
  bool targetExists=false;
  for(uint8_t i=0;i<lastTargets.count;++i)if(lastTargets.items[i].targetNumber==f.payload[0])targetExists=true;
  if(!targetExists){const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::ApduResponse,f.sequence,e,1);break;}
  uint8_t response[255]{};uint8_t responseLength=0;
  const bool ok=pn532.exchangeApdu(f.payload[0],f.payload+1,static_cast<uint8_t>(f.length-1),response,responseLength);
  uint8_t payload[256]{};payload[0]=ok?0:1;
  for(uint8_t i=0;ok&&i<responseLength;++i)payload[1+i]=response[i];
  Pn532Wire::Send(Serial,Pn532Wire::Type::ApduResponse,f.sequence,payload,static_cast<uint16_t>(1+(ok?responseLength:0)));
  break;
 }
 default:{const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,txSequence++,e,1);break;}
 }
}
void PollCard(){
 Pn532Targets observed{};
 if(pn532.pollTypeA(observed,500)){
  missedPolls=0;
  if(!targetsPresent||!SameTargets(observed,lastTargets)){
   lastTargets=observed;targetsPresent=true;SendTargets(lastTargets);\n   // Freeze the initialized RF inventory until the DH finishes this activation.\n   pollEnabled=false;
  }
  return;
 }
 if(targetsPresent&&++missedPolls>=3){targetsPresent=false;lastTargets={};missedPolls=0;SendLost();}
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
   if(targetsPresent)SendLost();
   targetsPresent=false;lastTargets={};missedPolls=0;
   SendDeviceInfo(txSequence++);
  }
 }
 now=millis();
 if(!pn532Ready&&static_cast<uint32_t>(now-lastProbeAt)>=3000)Probe();
 else if(pn532Ready&&pollEnabled&&static_cast<int32_t>(now-nextPollAt)>=0){PollCard();nextPollAt=millis()+200;}
}
