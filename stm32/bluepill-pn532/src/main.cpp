#include <Arduino.h>
#include <Wire.h>
#include <cstring>
#include "Pn532Controller.h"
#include "SerialProtocol.h"
#include "UpdateControl.h"

namespace {
Pn532Controller pn532;
bool pn532Ready=false,targetsPresent=false,pollEnabled=false;
Pn532Targets lastTargets{};
uint8_t missedPolls=0;
uint32_t lastProbeAt=0,nextPollAt=0,nextHealthCheckAt=0,nextInventoryRetryAt=0;
bool inventoryDirty=false;
uint16_t txSequence=1;
uint8_t pollTypes[15]{};
uint8_t pollFrequencies[15]{};
uint8_t pollTypeCount=0;
uint16_t pollDurationMs=1000;

void SendCapabilities(uint16_t seq){
 const uint8_t p[]={2,2,0x07,0x00};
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
 if(a.targetNumber!=b.targetNumber||a.pollType!=b.pollType||a.rawLength!=b.rawLength)return false;
 for(uint8_t i=0;i<a.rawLength;++i)if(a.rawData[i]!=b.rawData[i])return false;
 return true;
}
bool SameTargets(const Pn532Targets&a,const Pn532Targets&b){
 if(a.count!=b.count)return false;
 for(uint8_t i=0;i<a.count;++i)if(!SameTarget(a.items[i],b.items[i]))return false;
 return true;
}
bool SendTargets(const Pn532Targets& targets){
 // Inventory v3: count, then Tg / AutoPoll type / raw length / raw record.
 uint8_t p[160]{};size_t off=0;
 p[off++]=3;p[off++]=targets.count;
 for(uint8_t n=0;n<targets.count;++n){
  const Pn532Target&t=targets.items[n];
  p[off++]=t.targetNumber;p[off++]=t.pollType;p[off++]=t.rawLength;
  for(uint8_t i=0;i<t.rawLength;++i)p[off++]=t.rawData[i];
 }
 return Pn532Wire::Send(Serial,Pn532Wire::Type::TargetPresent,txSequence++,p,static_cast<uint16_t>(off));
}
bool SendLost(){return Pn532Wire::Send(Serial,Pn532Wire::Type::TargetLost,txSequence++,nullptr,0);}
void PublishInventory(){
 const bool sent=targetsPresent?SendTargets(lastTargets):SendLost();
 inventoryDirty=!sent;
 if(inventoryDirty)nextInventoryRetryAt=millis()+250;
}
// InRelease destroys PN532 target handles. Keep the firmware's cached inventory
// in sync with that hardware state so HELLO/ReaderState cannot resurrect a tag
// that has already been released. InDeselect is deliberately excluded: NCI
// Sleep retains the PN532 target context for a later InSelect.
void ForgetReleasedTarget(uint8_t targetNumber){
 if(targetNumber==0){
  targetsPresent=false;lastTargets={};missedPolls=0;
  // The Windows host keeps its own inventory cache. Always publish the
  // invalidation, even if our local cache was already empty, so a previous
  // missed notification cannot leave a released Tg visible to Android.
  PublishInventory();
  return;
 }
 Pn532Targets retained{};
 for(uint8_t i=0;i<lastTargets.count;++i){
  if(lastTargets.items[i].targetNumber!=targetNumber&&retained.count<kPn532MaxAutoPollTargets)
   retained.items[retained.count++]=lastTargets.items[i];
 }
 lastTargets=retained;
 targetsPresent=retained.count!=0;
 missedPolls=0;
 // TARGET_PRESENT is a full inventory replacement in the host bridge.
 // Send it when other targets survive; otherwise explicitly clear the host.
 PublishInventory();
}
void Probe(){
 pn532Ready=pn532.begin();lastProbeAt=millis();nextHealthCheckAt=lastProbeAt+3000;
 targetsPresent=false;lastTargets={};missedPolls=0;pn532.resetPollSchedule();
 PublishInventory();
 if(pn532Ready)SendDeviceInfo(txSequence++);
 else {const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,txSequence++,e,1);}
}
void Handle(const Pn532Wire::Frame&f){
 switch(f.type){
 case Pn532Wire::Type::Hello:
  SendCapabilities(f.sequence);SendDeviceInfo(f.sequence);
  // HELLO is a full inventory resynchronization, including the empty case.
  PublishInventory();
  break;
 case Pn532Wire::Type::Ping:
  Pn532Wire::Send(Serial,Pn532Wire::Type::Pong,f.sequence,f.payload,f.length);
  break;
 case Pn532Wire::Type::PollControl:{
  if(f.length<4||f.payload[0]>1||f.payload[1]>15||
     f.length!=static_cast<uint16_t>(4u+2u*f.payload[1])){
   const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,f.sequence,e,1);break;
  }
  const bool enable=f.payload[0]!=0;const uint8_t count=f.payload[1];
  const uint16_t nextDuration=static_cast<uint16_t>(f.payload[2])|
                              (static_cast<uint16_t>(f.payload[3])<<8);
  if(nextDuration==0){const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,f.sequence,e,1);break;}
  if(enable&&count==0){const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,f.sequence,e,1);break;}
  uint8_t nextTypes[15]{},nextFrequencies[15]{};bool valid=true;
  for(uint8_t i=0;i<count;++i){
   const uint8_t type=f.payload[4+2*i],frequency=f.payload[5+2*i];
   const bool known=type==0x00||type==0x01||type==0x02||type==0x03||
                    type==0x04||type==0x10||type==0x20||type==0x23||type==0x40||
                    type==0x41||type==0x42||type==0x80||type==0x81||
                    type==0x82;
   if(!known||frequency<1||frequency>10){valid=false;break;}
   for(uint8_t j=0;j<i;++j)if(nextTypes[j]==type)valid=false;
   nextTypes[i]=type;nextFrequencies[i]=frequency;
  }
  if(!valid){const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,f.sequence,e,1);break;}
  bool profileChanged=count!=pollTypeCount||nextDuration!=pollDurationMs;
  for(uint8_t i=0;!profileChanged&&i<count;++i)
   if(nextTypes[i]!=pollTypes[i]||nextFrequencies[i]!=pollFrequencies[i])profileChanged=true;
  if(profileChanged){
   pollTypeCount=count;
   for(uint8_t i=0;i<count;++i){pollTypes[i]=nextTypes[i];pollFrequencies[i]=nextFrequencies[i];}
   pn532.resetPollSchedule();
  }
  pollDurationMs=nextDuration;
  if(enable&&(!pollEnabled||profileChanged)){
   // Every new NCI discovery run starts at its first discovery period,
   // even when the requested profile is identical to the previous run.
   pn532.resetPollSchedule();
   targetsPresent=false;lastTargets={};missedPolls=0;pollEnabled=true;nextPollAt=millis();
   PublishInventory();
  }else if(!enable){pollEnabled=false;}
  const uint8_t ack[]={static_cast<uint8_t>(pollEnabled?1:0),pollTypeCount};
  Pn532Wire::Send(Serial,Pn532Wire::Type::PollControlAck,f.sequence,ack,sizeof(ack));
  break;
 }
 case Pn532Wire::Type::ApduRequest:{
  // Payload: PN532 Tg followed by one short APDU.
  if(!pn532Ready||!targetsPresent||
     (f.length!=1&&f.length<5)||f.length>63||f.payload[0]==0||f.payload[0]>2){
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
 case Pn532Wire::Type::FrameRequest:{
  // Payload: PN532 Tg followed by one raw NFC-A Frame-interface command.
  if(!pn532Ready||!targetsPresent||f.length<2||f.length>63||
     f.payload[0]==0||f.payload[0]>2){
   const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::FrameResponse,f.sequence,e,1);break;
  }
  uint8_t selectedPollType=0;
  for(uint8_t i=0;i<lastTargets.count;++i){
   const Pn532Target& target=lastTargets.items[i];
   if(target.targetNumber!=f.payload[0]||target.rawLength==0||
      target.rawData[0]!=target.targetNumber)continue;
   if(target.pollType==0x10&&
      (target.rawLength==9||target.rawLength==12||target.rawLength==15)&&
      target.rawData[4]+5u==target.rawLength&&target.rawData[3]==0x00)
    selectedPollType=0x10;
   else if(target.pollType==0x10&&
           (target.rawLength==9||target.rawLength==12||target.rawLength==15)&&
           target.rawData[4]+5u==target.rawLength&&
           target.rawData[3]!=0x00&&(target.rawData[3]&0x60)==0)
    selectedPollType=0x10;
   else if(target.pollType==0x03&&target.rawLength==14&&target.rawData[13]==0x00)
    selectedPollType=0x03;
   else if(target.pollType==0x04&&target.rawLength==7)
    selectedPollType=0x04;
   else if((target.pollType==0x11||target.pollType==0x12)&&
           (target.rawLength==19||target.rawLength==21)&&
           target.rawData[1]+1u==target.rawLength&&target.rawData[2]==0x01)
    selectedPollType=target.pollType;
  }
  if(selectedPollType==0){
   const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::FrameResponse,f.sequence,e,1);break;
  }
  uint8_t response[255]{};uint8_t responseLength=0;
  const bool ok=pn532.exchangeFrame(f.payload[0],selectedPollType,
                                    f.payload+1,static_cast<uint8_t>(f.length-1),
                                    response,responseLength);
  uint8_t payload[256]{};payload[0]=ok?0:1;
  for(uint8_t i=0;ok&&i<responseLength;++i)payload[1+i]=response[i];
  Pn532Wire::Send(Serial,Pn532Wire::Type::FrameResponse,f.sequence,payload,
                  static_cast<uint16_t>(1+(ok?responseLength:0)));
  break;
 }
 case Pn532Wire::Type::DepActivateRequest:{
  // Payload: Tg, PN532 poll type, NFCID1 length/data (A only), Gi length/data.
  if(!pn532Ready||!targetsPresent||f.length<4||f.payload[0]==0||f.payload[0]>2){
   const uint8_t e[]={0x01,0x00};Pn532Wire::Send(Serial,Pn532Wire::Type::DepActivateResponse,f.sequence,e,2);break;
  }
  const uint8_t targetNumber=f.payload[0],pollType=f.payload[1],uidLength=f.payload[2];
  uint16_t offset=3;
  if(uidLength>10||offset+uidLength+1>f.length){
   const uint8_t e[]={0x01,0x00};Pn532Wire::Send(Serial,Pn532Wire::Type::DepActivateResponse,f.sequence,e,2);break;
  }
  const uint8_t* uid=f.payload+offset;offset+=uidLength;
  const uint8_t generalLength=f.payload[offset++];
  if(generalLength>48||offset+generalLength!=f.length){
   const uint8_t e[]={0x01,0x00};Pn532Wire::Send(Serial,Pn532Wire::Type::DepActivateResponse,f.sequence,e,2);break;
  }
  const uint8_t* generalBytes=f.payload+offset;
  bool targetValid=false;
  for(uint8_t i=0;i<lastTargets.count;++i){
   const Pn532Target& target=lastTargets.items[i];
   if(target.targetNumber!=targetNumber||target.rawLength==0||
      target.rawData[0]!=target.targetNumber)continue;
   if(pollType==0x40&&target.pollType==0x40&&uidLength==4&&
      target.rawLength==9&&(target.rawData[3]&0x40)!=0&&
      target.rawData[4]==4&&memcmp(target.rawData+5,uid,4)==0)
    targetValid=true;
   else if((pollType==0x41||pollType==0x42)&&target.pollType==pollType&&
           uidLength==0&&lastTargets.count==1&&
           (target.rawLength==19||target.rawLength==21)&&
           target.rawData[1]+1u==target.rawLength&&target.rawData[2]==0x01)
    targetValid=true;
  }
  uint8_t atr[255]{};uint8_t atrLength=255;
  const bool ok=targetValid&&pn532.activateNfcDep(targetNumber,pollType,uid,uidLength,
                                                  generalBytes,generalLength,atr,atrLength);
  uint8_t response[256]{};response[0]=ok?0:1;response[1]=ok?atrLength:0;
  for(uint8_t i=0;ok&&i<atrLength;++i)response[2+i]=atr[i];
  Pn532Wire::Send(Serial,Pn532Wire::Type::DepActivateResponse,f.sequence,response,
                  static_cast<uint16_t>(2+(ok?atrLength:0)));
  break;
 }
 case Pn532Wire::Type::DepDataRequest:{
  if(!pn532Ready||!pn532.nfcDepActive()||f.length<2||f.payload[0]!=1||
     f.length>253){
   const uint8_t e[]={0x01,0x00};Pn532Wire::Send(Serial,Pn532Wire::Type::DepDataResponse,f.sequence,e,2);break;
  }
  uint8_t response[255]{};uint8_t responseLength=255;
  const bool ok=pn532.exchangeNfcDep(f.payload+1,static_cast<uint8_t>(f.length-1),
                                     response,responseLength);
  uint8_t payload[256]{};payload[0]=ok?0:1;payload[1]=ok?responseLength:0;
  for(uint8_t i=0;ok&&i<responseLength;++i)payload[2+i]=response[i];
  Pn532Wire::Send(Serial,Pn532Wire::Type::DepDataResponse,f.sequence,payload,
                  static_cast<uint16_t>(2+(ok?responseLength:0)));
  break;
 }
 case Pn532Wire::Type::BootloaderRequest:{
  if(f.length!=0){const uint8_t e[]={0x01};Pn532Wire::Send(Serial,Pn532Wire::Type::BootloaderResponse,f.sequence,e,1);break;}
  // Do not tell the host that the updater request succeeded unless the
  // backup-domain marker can be read back. The resident updater uses this
  // marker after reset to decide whether to stay in updater mode.
  if(!WsaRequestUpdate()){
   const uint8_t e[]={0x02};
   Pn532Wire::Send(Serial,Pn532Wire::Type::BootloaderResponse,f.sequence,e,sizeof(e));
   break;
  }
  const uint8_t ack[]={0x00};
  Pn532Wire::Send(Serial,Pn532Wire::Type::BootloaderResponse,f.sequence,ack,sizeof(ack));
  Serial.flush();delay(150);Serial.end();delay(100);NVIC_SystemReset();
  break;
 }
 case Pn532Wire::Type::DepReleaseRequest:{
  // Legacy wire message name retained for compatibility; payload is
  // {PN532 Tg, NCI deactivation type}. The PN532 chooses the real RF action.
  uint8_t failure=0;
  const bool valid=pn532Ready&&f.length==2&&f.payload[0]<=2&&
      (f.payload[0]!=0||f.payload[1]==0)&&f.payload[1]<=4;
  const bool ok=valid&&pn532.controlTarget(f.payload[0],f.payload[1],&failure);
  if(!valid)failure=1;
  // Operations 0 and 3 are InRelease (one target or all targets). Their
  // success invalidates the released PN532 Tg handles; operations 1 and 2
  // are InDeselect and retain the target for a subsequent InSelect.
  if(ok&&(f.payload[1]==0||f.payload[1]==3))
   ForgetReleasedTarget(f.payload[0]);
  const uint8_t response[]={static_cast<uint8_t>(ok?0:1),static_cast<uint8_t>(ok?0:failure)};
  Pn532Wire::Send(Serial,Pn532Wire::Type::DepReleaseResponse,f.sequence,response,sizeof(response));
  break;
 }
 default:{const uint8_t e[]={0x02};Pn532Wire::Send(Serial,Pn532Wire::Type::Error,txSequence++,e,1);break;}
 }
}
void PollCard(){
 Pn532Targets observed{};bool performed=false;
 if(pollTypeCount==0)return;
 const uint16_t pollTimeout=pollDurationMs>1800?1800:pollDurationMs;
 if(pn532.pollAuto(observed,pollTypes,pollFrequencies,pollTypeCount,performed,pollTimeout)){
  if(!performed)return; // This discovery period has no technology due by frequency.
  if(observed.count>0){
   missedPolls=0;
   if(!targetsPresent||!SameTargets(observed,lastTargets)){
    lastTargets=observed;targetsPresent=true;PublishInventory();
    // Hold initialized Tg identities until Android ends this dynamic batch.
    pollEnabled=false;
   }
   return;
  }
 }
 if(targetsPresent&&++missedPolls>=3){targetsPresent=false;lastTargets={};missedPolls=0;PublishInventory();}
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
 if(inventoryDirty&&static_cast<int32_t>(now-nextInventoryRetryAt)>=0){
  nextInventoryRetryAt=now+250;
  inventoryDirty=!(targetsPresent?SendTargets(lastTargets):SendLost());
 }
 if(pn532Ready&&static_cast<int32_t>(now-nextHealthCheckAt)>=0){
  nextHealthCheckAt=now+2000;
  if(!pn532.checkConnection()){
   pn532Ready=false;lastProbeAt=now;
   targetsPresent=false;lastTargets={};missedPolls=0;
   PublishInventory();
   SendDeviceInfo(txSequence++);
  }
 }
 now=millis();
 if(!pn532Ready&&static_cast<uint32_t>(now-lastProbeAt)>=3000)Probe();
 else if(pn532Ready&&pollEnabled&&static_cast<int32_t>(now-nextPollAt)>=0){PollCard();nextPollAt=millis()+pollDurationMs;}
}
