#pragma once
// Windows host transport for the Blue Pill PN32 protocol.
#include <Windows.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <string>
#include <vector>

class Pn532Serial {
public:
 struct Target { bool present=false; std::vector<uint8_t> uid; uint8_t atqa[2]{}; uint8_t sak=0; std::vector<uint8_t> ats; };
 bool Open(const std::string& port,std::string& error){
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
   if(f.type==0x10){gotInfo=true;if(f.payload.size()!=5||f.payload[0]!=0){error="PN532 reports not ready";Close();return false;}}
   Process(f);
  }
  if(!gotCaps||!gotInfo){error="PN32 handshake timed out";Close();return false;}
  return true;
 }
 void Close(){if(handle_!=INVALID_HANDLE_VALUE){CloseHandle(handle_);handle_=INVALID_HANDLE_VALUE;}buffer_.clear();target_={};}
 bool IsOpen()const{return handle_!=INVALID_HANDLE_VALUE;}
 const Target& CurrentTarget()const{return target_;}
 void Pump(){Frame f{};while(ReadFrame(f,2))Process(f);}
 bool Exchange(const std::vector<uint8_t>& apdu,std::vector<uint8_t>& response){
  response.clear();if(!IsOpen()||apdu.size()<4||apdu.size()>62)return false;
  const uint16_t seq=++sequence_;
  if(!Send(0x30,seq,apdu))return false;
  const ULONGLONG deadline=GetTickCount64()+3000;
  while(GetTickCount64()<deadline){
   Frame f{};if(!ReadFrame(f,50))continue;
   if(f.type==0x31&&f.sequence==seq){
    if(f.payload.empty()||f.payload[0]!=0)return false;
    response.assign(f.payload.begin()+1,f.payload.end());return !response.empty();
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
  std::vector<uint8_t>b{'P','N','3','2',1,type,static_cast<uint8_t>(seq),static_cast<uint8_t>(seq>>8),static_cast<uint8_t>(payload.size()),static_cast<uint8_t>(payload.size()>>8)};
  b.insert(b.end(),payload.begin(),payload.end());const uint16_t crc=Crc(b.data()+4,b.size()-4);
  b.push_back(static_cast<uint8_t>(crc));b.push_back(static_cast<uint8_t>(crc>>8));
  DWORD done=0;return WriteFile(handle_,b.data(),static_cast<DWORD>(b.size()),&done,nullptr)&&done==b.size();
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
    if(buffer_[4]!=1||len>256){buffer_.erase(buffer_.begin());continue;}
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
  if(f.type==0x20&&f.payload.size()>=9){
   const size_t n=f.payload[0];if((n==4||n==7||n==10)&&f.payload.size()>=n+5){
    target_.present=true;target_.uid.assign(f.payload.begin()+1,f.payload.begin()+1+n);
    target_.atqa[0]=f.payload[1+n];target_.atqa[1]=f.payload[2+n];target_.sak=f.payload[3+n];
    const size_t atsLen=f.payload[4+n];if(atsLen<=20&&f.payload.size()==n+5+atsLen)target_.ats.assign(f.payload.begin()+static_cast<std::ptrdiff_t>(n+5),f.payload.end());else target_={};
   }
  }else if(f.type==0x21){target_={};}
 }
 HANDLE handle_=INVALID_HANDLE_VALUE;
 std::vector<uint8_t> buffer_;
 Target target_{};
 uint16_t sequence_=100;
};