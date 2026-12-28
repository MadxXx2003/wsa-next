#pragma once
// Windows host transport for the Blue Pill PN32 protocol.
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <utility>
#include <vector>

class Pn532Serial {
public:
 struct Target {
  bool present=false;
  uint8_t targetNumber=0;
  std::vector<uint8_t> uid;
  uint8_t atqa[2]{};
  uint8_t sak=0;
  std::vector<uint8_t> ats;
  uint8_t pollType=0;
  std::vector<uint8_t> rawData;
 };
 bool Open(const std::string& port,std::string& error,bool requirePn532Ready=true){
  std::string path=port.rfind("\\\\.\\",0)==0?port:"\\\\.\\"+port;
  handle_=CreateFileA(path.c_str(),GENERIC_READ|GENERIC_WRITE,0,nullptr,OPEN_EXISTING,0,nullptr);
  if(handle_==INVALID_HANDLE_VALUE){error="CreateFile failed: "+std::to_string(GetLastError());return false;}
  DCB dcb{};dcb.DCBlength=sizeof(dcb);
  if(!GetCommState(handle_,&dcb)){error="GetCommState failed";Close();return false;}
  dcb.BaudRate=115200;dcb.ByteSize=8;dcb.Parity=NOPARITY;dcb.StopBits=ONESTOPBIT;
  dcb.fBinary=TRUE;dcb.fDtrControl=DTR_CONTROL_ENABLE;dcb.fRtsControl=RTS_CONTROL_ENABLE;
  if(!SetCommState(handle_,&dcb)){error="SetCommState failed";Close();return false;}
  COMMTIMEOUTS t{};t.ReadIntervalTimeout=MAXDWORD;t.ReadTotalTimeoutConstant=10;t.ReadTotalTimeoutMultiplier=0;
  t.WriteTotalTimeoutConstant=1000;t.WriteTotalTimeoutMultiplier=10;
  if(!SetCommTimeouts(handle_,&t)){error="SetCommTimeouts failed";Close();return false;}
  SetupComm(handle_,4096,4096);PurgeComm(handle_,PURGE_RXCLEAR|PURGE_TXCLEAR);
  uint16_t seq=1;if(!Send(0x01,seq,{})){error="HELLO write failed";Close();return false;}
  const ULONGLONG deadline=GetTickCount64()+2500;bool gotCaps=false,gotInfo=false;
  while(GetTickCount64()<deadline&&!(gotCaps&&gotInfo)){
   Frame f{};if(!ReadFrame(f,100))continue;
   if(f.type==0x02)gotCaps=true;
   if(f.type==0x10){gotInfo=true;if(f.payload.size()!=5||(requirePn532Ready&&f.payload[0]!=0)){error="PN532 reports not ready";Close();return false;}}
   Process(f);
  }
  if(!gotCaps||!gotInfo){error="PN32 handshake timed out";Close();return false;}
  return true;
 }
 void Close(){if(handle_!=INVALID_HANDLE_VALUE){CloseHandle(handle_);handle_=INVALID_HANDLE_VALUE;}buffer_.clear();targets_.clear();polling_=false;pollingKnown_=false;pollProfile_.clear();pollDurationMs_=1000;depActive_=false;}
 bool IsOpen()const{return handle_!=INVALID_HANDLE_VALUE;}
 const std::vector<Target>& CurrentTargets()const{return targets_;}
 const Target* FindTarget(uint8_t targetNumber)const{
  for(const auto& target:targets_)if(target.targetNumber==targetNumber)return &target;
  return nullptr;
 }
 bool SetPolling(bool enabled,const std::vector<std::pair<uint8_t,uint8_t>>& profile,
                 uint16_t totalDurationMs){
  if(!IsOpen()||profile.size()>15||totalDurationMs==0)return false;
  // PN532 InAutoPoll type 0x00 is the standard generic NFC-A poll
  // request (106 kbps). It is a valid technology value, not a missing
  // entry; rejecting zero here aborts every mixed Android profile that
  // contains Poll-A. Keep the frequency bounds aligned with firmware.
  for(const auto& entry:profile)
   if(entry.second<1||entry.second>10)return false;
  if(pollingKnown_&&polling_==enabled&&pollProfile_==profile&&
     pollDurationMs_==totalDurationMs)return true;
  std::vector<uint8_t> payload{
   static_cast<uint8_t>(enabled?1:0),static_cast<uint8_t>(profile.size()),
   static_cast<uint8_t>(totalDurationMs),static_cast<uint8_t>(totalDurationMs>>8)};
  for(const auto& entry:profile){payload.push_back(entry.first);payload.push_back(entry.second);}
  const uint16_t seq=++sequence_;
  if(!Send(0x05,seq,payload))return false;
  const ULONGLONG deadline=GetTickCount64()+1000;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x06&&f.sequence==seq){
    if(f.payload.size()!=2||f.payload[0]!=(enabled?1:0)||f.payload[1]!=profile.size())return false;
    polling_=enabled;pollingKnown_=true;pollProfile_=profile;
    pollDurationMs_=totalDurationMs;return true;
   }
   Process(f);
  }
  return false;
 }
 void Pump(){Frame f{};while(ReadFrame(f,2))Process(f);}
 bool Exchange(uint8_t targetNumber,const std::vector<uint8_t>& apdu,std::vector<uint8_t>& response){
  response.clear();if(!IsOpen()||targetNumber==0||!FindTarget(targetNumber)||(!apdu.empty()&&apdu.size()<4)||apdu.size()>62)return false;
  std::vector<uint8_t> payload;payload.reserve(apdu.size()+1);payload.push_back(targetNumber);
  payload.insert(payload.end(),apdu.begin(),apdu.end());
  const uint16_t seq=++sequence_;
  if(!Send(0x30,seq,payload))return false;
  const ULONGLONG deadline=GetTickCount64()+3000;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x31&&f.sequence==seq){
    if(f.payload.empty()||f.payload[0]!=0)return false;
    response.assign(f.payload.begin()+1,f.payload.end());return true; // Empty response is valid for I_BLOCK presence checks.
   }
   Process(f);
  }
  return false;
 }
 bool ActivateNfcDep(uint8_t targetNumber,uint8_t pollType,
                      const std::vector<uint8_t>& uid,
                      const std::vector<uint8_t>& generalBytes,
                      std::vector<uint8_t>& atrResponse){
  atrResponse.clear();
  const auto* target=FindTarget(targetNumber);
  const bool typeA=target&&pollType==0x40&&target->pollType==0x40&&
                   uid.size()==4&&target->rawData.size()==9&&
                   (target->rawData[3]&0x40)!=0&&target->rawData[4]==4&&
                   std::equal(uid.begin(),uid.end(),target->rawData.begin()+5);
  const bool typeF=target&&(pollType==0x41||pollType==0x42)&&
                   target->pollType==pollType&&uid.empty()&&targets_.size()==1&&
                   (target->rawData.size()==19||target->rawData.size()==21)&&
                   target->rawData[1]+1u==target->rawData.size()&&target->rawData[2]==0x01;
  if(!IsOpen()||depActive_||(!typeA&&!typeF)||generalBytes.size()>48)return false;
  std::vector<uint8_t> payload{targetNumber,pollType,static_cast<uint8_t>(uid.size())};
  payload.insert(payload.end(),uid.begin(),uid.end());
  payload.push_back(static_cast<uint8_t>(generalBytes.size()));
  payload.insert(payload.end(),generalBytes.begin(),generalBytes.end());
  const uint16_t seq=++sequence_;
  if(!Send(0x34,seq,payload))return false;
  const ULONGLONG deadline=GetTickCount64()+5000;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x35&&f.sequence==seq){
    if(f.payload.size()<2||f.payload[0]!=0||
       f.payload[1]!=f.payload.size()-2)return false;
    atrResponse.assign(f.payload.begin()+2,f.payload.end());
    if(atrResponse.size()<15)return false;
    depActive_=true;return true;
   }
   Process(f);
  }
  return false;
 }
 bool ExchangeNfcDep(const std::vector<uint8_t>& data,std::vector<uint8_t>& response){
  response.clear();
  if(!IsOpen()||!depActive_||data.empty()||data.size()>252)return false;
  std::vector<uint8_t> payload;payload.reserve(data.size()+1);payload.push_back(1);
  payload.insert(payload.end(),data.begin(),data.end());
  const uint16_t seq=++sequence_;
  if(!Send(0x36,seq,payload))return false;
  const ULONGLONG deadline=GetTickCount64()+5000;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x37&&f.sequence==seq){
    if(f.payload.size()<2||f.payload[0]!=0||
       f.payload[1]!=f.payload.size()-2)return false;
    response.assign(f.payload.begin()+2,f.payload.end());return true;
   }
   Process(f);
  }
  return false;
 }
 bool RequestBootloader(){
  if(!IsOpen())return false;
  const uint16_t seq=++sequence_;
  if(!Send(0x40,seq,{}))return false;
  const ULONGLONG deadline=GetTickCount64()+2500;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,100))continue;
   if(f.type==0x41&&f.sequence==seq)return f.payload.size()==1&&f.payload[0]==0;
   Process(f);
  }
  return false;
 }
 bool ControlTarget(uint8_t targetNumber,uint8_t operation,uint8_t* failureCode=nullptr){
  // Codes: 1 ARG, 2 WRITE/ACK, 3 TIME, 4 FRAME, 0x80|STATUS, 6 LINK.
  if(failureCode)*failureCode=0;
  if(!IsOpen()){
   if(failureCode)*failureCode=6;
   return false;
  }
  if(targetNumber>2||(targetNumber==0&&operation!=0)||operation>4){
   if(failureCode)*failureCode=1;
   return false;
  }
  const uint16_t seq=++sequence_;
  if(!Send(0x38,seq,std::vector<uint8_t>{targetNumber,operation})){
   if(failureCode)*failureCode=6;
   return false;
  }
  const ULONGLONG deadline=GetTickCount64()+2500;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x39&&f.sequence==seq){
    if(f.payload.size()!=2){if(failureCode)*failureCode=4;return false;}
    if(failureCode)*failureCode=f.payload[1];
    if(f.payload[0]!=0)return false;
    depActive_=false;
    // Firmware pauses InAutoPoll as soon as it publishes an inventory. After
    // InRelease(all), the next discovery cycle must send PollControl again even
    // when the requested profile is byte-for-byte unchanged; otherwise this
    // host cache falsely reports polling enabled and Android never sees the
    // target's second activation after NCI Discovery deactivation.
    if(operation==0)pollingKnown_=false;
    return true;
   }
   Process(f);
  }
  if(failureCode)*failureCode=3;
  return false;
 }
 bool ExchangeFrame(uint8_t targetNumber,const std::vector<uint8_t>& rfFrame,std::vector<uint8_t>& response){
  response.clear();
  const auto* target=FindTarget(targetNumber);
  const bool type1=target&&target->pollType==0x04&&target->rawData.size()==7&&
                   target->rawData[0]==targetNumber;
  const bool type2=target&&target->pollType==0x10&&target->sak==0x00&&
                   target->rawData.size()==5+target->uid.size()&&
                   target->rawData[0]==targetNumber&&target->rawData[4]==target->uid.size();
  const bool mifare=target&&target->pollType==0x10&&target->sak!=0x00&&
                    (target->sak&0x60)==0&&target->rawData.size()==5+target->uid.size()&&
                    target->rawData[0]==targetNumber&&target->rawData[3]==target->sak&&
                    target->rawData[4]==target->uid.size();
  const bool type3=target&&(target->pollType==0x11||target->pollType==0x12)&&
                   (target->rawData.size()==19||target->rawData.size()==21)&&
                   target->rawData[0]==targetNumber;
  const bool typeB=target&&target->pollType==0x03&&target->rawData.size()==14&&target->rawData[13]==0x00&&
                   target->rawData[0]==targetNumber;
  if(!IsOpen()||!target||targetNumber==0||(!type1&&!type2&&!mifare&&!type3&&!typeB)||
     rfFrame.empty()||rfFrame.size()>62)return false;
  std::vector<uint8_t> payload;payload.reserve(rfFrame.size()+1);payload.push_back(targetNumber);
  payload.insert(payload.end(),rfFrame.begin(),rfFrame.end());
  const uint16_t seq=++sequence_;
  if(!Send(0x32,seq,payload))return false;
  const ULONGLONG deadline=GetTickCount64()+3000;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x33&&f.sequence==seq){
    if(f.payload.empty()||f.payload[0]!=0)return false;
    response.assign(f.payload.begin()+1,f.payload.end());return true;
   }
   Process(f);
  }
  return false;
 }
private:
 struct Frame{uint8_t type=0;uint16_t sequence=0;std::vector<uint8_t> payload;};
 static uint16_t Crc(const uint8_t*p,size_t n){uint16_t c=0xFFFF;for(size_t i=0;i<n;++i){c^=static_cast<uint16_t>(p[i])<<8;for(int b=0;b<8;++b)c=(c&0x8000)?static_cast<uint16_t>((c<<1)^0x1021):static_cast<uint16_t>(c<<1);}return c;}
 bool Send(uint8_t type,uint16_t seq,const std::vector<uint8_t>& payload){
  if(!IsOpen()||payload.size()>256)return false;
  std::vector<uint8_t>b{'P','N','3','2',2,type,static_cast<uint8_t>(seq),static_cast<uint8_t>(seq>>8),static_cast<uint8_t>(payload.size()),static_cast<uint8_t>(payload.size()>>8)};
  b.insert(b.end(),payload.begin(),payload.end());const uint16_t crc=Crc(b.data()+4,b.size()-4);
  b.push_back(static_cast<uint8_t>(crc));b.push_back(static_cast<uint8_t>(crc>>8));
  size_t sent=0;
  while(sent<b.size()){
   DWORD done=0;
   if(!WriteFile(handle_,b.data()+sent,static_cast<DWORD>(b.size()-sent),&done,nullptr)||done==0)
    return false;
   sent+=done;
  }
  return true;
 }
 bool ReadFrame(Frame& out,DWORD timeout){
  static constexpr std::array<uint8_t,4> magic{'P','N','3','2'};
  const ULONGLONG deadline=GetTickCount64()+timeout;
  for(;;){
   for(;;){
    auto it=std::search(buffer_.begin(),buffer_.end(),magic.begin(),magic.end());
    if(it==buffer_.end()){if(buffer_.size()>3)buffer_.erase(buffer_.begin(),buffer_.end()-3);break;}
    if(it!=buffer_.begin())buffer_.erase(buffer_.begin(),it);
    if(buffer_.size()<10)break;
    const size_t len=static_cast<size_t>(buffer_[8])|(static_cast<size_t>(buffer_[9])<<8);
    if(buffer_[4]!=2||len>256){buffer_.erase(buffer_.begin());continue;}
    const size_t total=12+len;if(buffer_.size()<total)break;
    const uint16_t got=static_cast<uint16_t>(buffer_[total-2]|(buffer_[total-1]<<8));
    if(Crc(buffer_.data()+4,total-6)!=got){buffer_.erase(buffer_.begin());continue;}
    out.type=buffer_[5];out.sequence=static_cast<uint16_t>(buffer_[6]|(buffer_[7]<<8));
    out.payload.assign(buffer_.begin()+10,buffer_.begin()+10+len);
    buffer_.erase(buffer_.begin(),buffer_.begin()+total);return true;
   }
   if(GetTickCount64()>=deadline)return false;
   uint8_t byte=0;DWORD got=0;
   if(ReadFile(handle_,&byte,1,&got,nullptr)&&got)buffer_.push_back(byte);
  }
 }
 void Process(const Frame& f){
  if(f.type==0x10){
   // DeviceInfo is emitted on firmware startup and PN532 recovery. The MCU
   // may have reset while the COM handle remained open, so the host's cached
   // polling state is no longer authoritative. Force the next ReaderState
   // request to resend PollControl instead of falsely assuming polling is on.
   if(f.payload.size()==5){
    targets_.clear();depActive_=false;
    polling_=false;pollingKnown_=false;pollProfile_.clear();pollDurationMs_=1000;
   }
  }else if(f.type==0x20){
   targets_.clear();depActive_=false;
   if(f.payload.size()<2||f.payload[1]>2)return;
   const uint8_t inventoryVersion=f.payload[0];
   const size_t count=f.payload[1];size_t off=2;
   if(inventoryVersion==2){
    for(size_t i=0;i<count;++i){
     if(off+2>f.payload.size()){targets_.clear();return;}
     Target target{};target.targetNumber=f.payload[off++];
     const size_t uidLength=f.payload[off++];
     if(target.targetNumber==0||target.targetNumber>2||
        (uidLength!=4&&uidLength!=7&&uidLength!=10)||off+uidLength+4>f.payload.size()){
      targets_.clear();return;
     }
     target.uid.assign(f.payload.begin()+static_cast<std::ptrdiff_t>(off),
                       f.payload.begin()+static_cast<std::ptrdiff_t>(off+uidLength));off+=uidLength;
     target.atqa[0]=f.payload[off++];target.atqa[1]=f.payload[off++];target.sak=f.payload[off++];
     const size_t atsLength=f.payload[off++];
     if(atsLength>20||off+atsLength>f.payload.size()){targets_.clear();return;}
     target.ats.assign(f.payload.begin()+static_cast<std::ptrdiff_t>(off),
                       f.payload.begin()+static_cast<std::ptrdiff_t>(off+atsLength));off+=atsLength;
     // Re-encode the complete genuine legacy Type-A metadata into the generic
     // record shape so a new Windows bridge can still talk to old v2 firmware.
     target.pollType=(target.sak&0x20)!=0?0x20:0x10;
     target.rawData={target.targetNumber,target.atqa[0],target.atqa[1],
                     target.sak,static_cast<uint8_t>(target.uid.size())};
     target.rawData.insert(target.rawData.end(),target.uid.begin(),target.uid.end());
     if(!target.ats.empty()){
      target.rawData.push_back(static_cast<uint8_t>(target.ats.size()+1));
      target.rawData.insert(target.rawData.end(),target.ats.begin(),target.ats.end());
     }
     target.present=true;targets_.push_back(std::move(target));
    }
   }else if(inventoryVersion==3){
    for(size_t i=0;i<count;++i){
     if(off+3>f.payload.size()){targets_.clear();return;}
     Target target{};target.targetNumber=f.payload[off++];target.pollType=f.payload[off++];
     const size_t rawLength=f.payload[off++];
     if(rawLength==0||rawLength>64||off+rawLength>f.payload.size()||
        target.targetNumber==0||target.targetNumber>2){targets_.clear();return;}
     target.rawData.assign(f.payload.begin()+static_cast<std::ptrdiff_t>(off),
                           f.payload.begin()+static_cast<std::ptrdiff_t>(off+rawLength));
     off+=rawLength;
     const uint8_t rawTg=target.rawData[0];
     if(rawTg!=target.targetNumber){targets_.clear();return;}
     for(const auto& existing:targets_)
      if(existing.targetNumber==target.targetNumber){targets_.clear();return;}
     if(target.pollType==0x23){
      if(rawLength<14||static_cast<size_t>(14u+target.rawData[13])!=rawLength){targets_.clear();return;}
     }else if(target.pollType==0x11||target.pollType==0x12){
      if(rawLength<19||(target.rawData[1]!=18&&target.rawData[1]!=20)||
         target.rawData[2]!=0x01||static_cast<size_t>(1u+target.rawData[1])!=rawLength){targets_.clear();return;}
     }else if(target.pollType==0x04&&rawLength!=7){targets_.clear();return;}
     if(target.pollType==0x10||target.pollType==0x20||target.pollType==0x40){
      if(rawLength<5){targets_.clear();return;}
      const size_t uidLength=target.rawData[4];
      if(5+uidLength>rawLength){targets_.clear();return;}
      target.atqa[0]=target.rawData[1];target.atqa[1]=target.rawData[2];
      target.sak=target.rawData[3];
      target.uid.assign(target.rawData.begin()+5,
                        target.rawData.begin()+static_cast<std::ptrdiff_t>(5+uidLength));
      const size_t atsOffset=5+uidLength;
      if((target.sak&0x20)!=0&&atsOffset<rawLength){
       const size_t tl=target.rawData[atsOffset];
       if(tl>=2&&atsOffset+tl==rawLength)
        target.ats.assign(target.rawData.begin()+static_cast<std::ptrdiff_t>(atsOffset+1),
                          target.rawData.end());
      }
     }else if((target.pollType==0x11||target.pollType==0x12||
               target.pollType==0x41||target.pollType==0x42)&&rawLength>=11){
      target.uid.assign(target.rawData.begin()+3,target.rawData.begin()+11);
     }else if(target.pollType==0x04&&rawLength==7){
      target.uid.assign(target.rawData.begin()+3,target.rawData.end());
     }else if(target.pollType==0x23&&rawLength>=14){
      target.uid.assign(target.rawData.begin()+1,target.rawData.begin()+5);
     }
     target.present=true;targets_.push_back(std::move(target));
    }
   }else{
    return;
   }
   if(off!=f.payload.size())targets_.clear();
  }else if(f.type==0x21){targets_.clear();depActive_=false;}
 }

 HANDLE handle_=INVALID_HANDLE_VALUE;
 std::vector<uint8_t> buffer_;
 std::vector<Target> targets_;
 uint16_t sequence_=100;
 bool polling_=false;
 bool pollingKnown_=false;
 std::vector<std::pair<uint8_t,uint8_t>> pollProfile_;
 uint16_t pollDurationMs_=1000;
 bool depActive_=false;
};
