// Windows PC/SC endpoint. Android reaches this loopback listener through adb reverse.
#include <winsock2.h>
#include <Windows.h>
#include "Pcsc.h"
#include "Protocol.h"
#include <array>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <memory>
#include <span>
#include <vector>
#pragma comment(lib, "Ws2_32.lib")
#pragma comment(lib, "Winscard.lib")
namespace {
using namespace WN::Nfc; using Wire::Decoder; using Wire::Type;
constexpr std::uint16_t kPort=37373; constexpr std::size_t kBuf=64*1024;
bool Absent(LONG e){return e==SCARD_E_NO_SMARTCARD||e==SCARD_E_NO_READERS_AVAILABLE||e==SCARD_E_READER_UNAVAILABLE||e==SCARD_W_REMOVED_CARD;}
bool SendAll(SOCKET s,std::span<const std::uint8_t>b){size_t n=0;while(n<b.size()){int k=send(s,reinterpret_cast<const char*>(b.data()+n),static_cast<int>(b.size()-n),0);if(k<=0)return false;n+=static_cast<size_t>(k);}return true;}
bool SendFrame(SOCKET s,Type t,std::span<const std::uint8_t>p){auto b=Wire::Encode(t,p);return SendAll(s,b);}
void U32(std::vector<std::uint8_t>&o,uint32_t v){o.push_back(static_cast<uint8_t>(v>>24));o.push_back(static_cast<uint8_t>(v>>16));o.push_back(static_cast<uint8_t>(v>>8));o.push_back(static_cast<uint8_t>(v));}
std::vector<std::uint8_t> State(const Connection*c,LONG e){std::vector<std::uint8_t>p;bool absent=!c&&Absent(e);p.push_back(c?1:absent?0:2);p.push_back(c&&c->protocol()==SCARD_PROTOCOL_T1?2:c&&c->protocol()==SCARD_PROTOCOL_T0?1:0);const auto&atr=c?c->atr():std::vector<uint8_t>{};p.push_back(static_cast<uint8_t>(atr.size()>>8));p.push_back(static_cast<uint8_t>(atr.size()));p.insert(p.end(),atr.begin(),atr.end());if(!c&&!absent&&e!=SCARD_S_SUCCESS)U32(p,static_cast<uint32_t>(e));return p;}
void Refresh(std::unique_ptr<Connection>&card,LONG&error){auto scan=Inspect();if(scan.error!=SCARD_S_SUCCESS){card.reset();error=scan.error;return;}const Reader*chosen=nullptr;for(const auto&r:scan.readers)if(r.error==SCARD_S_SUCCESS){chosen=&r;break;}if(!chosen){card.reset();error=SCARD_E_NO_SMARTCARD;return;}if(card&&card->reader()==chosen->name&&card->protocol()==chosen->protocol&&card->atr()==chosen->atr){error=SCARD_S_SUCCESS;return;}card.reset();card=Connection::Open(chosen->name,error);if(!card&&Absent(error))error=SCARD_E_NO_SMARTCARD;}
void Session(SOCKET s){Decoder dec;std::array<uint8_t,kBuf>buf{};std::unique_ptr<Connection>card;LONG err=SCARD_E_NO_SMARTCARD;bool greeted=false;auto state=[&]{auto p=State(card.get(),err);return SendFrame(s,Type::ReaderState,p);};for(;;){int n=recv(s,reinterpret_cast<char*>(buf.data()),static_cast<int>(buf.size()),0);if(n<=0)break;if(!dec.Feed(std::span<const uint8_t>(buf.data(),static_cast<size_t>(n))))break;while(auto f=dec.Next()){switch(f->type){case Type::Hello:{if(greeted||!f->payload.empty())return;greeted=true;constexpr std::array<uint8_t,4>h{'P','C','S','C'};if(!SendFrame(s,Type::Hello,h))return;Refresh(card,err);if(!state())return;break;}case Type::ReaderState:if(!greeted||!f->payload.empty())return;Refresh(card,err);if(!state())return;break;case Type::ApduRequest:{if(!greeted||f->payload.size()<4)return;Refresh(card,err);TransmitResult r;if(card){r=card->Exchange(f->payload);if(r.error!=SCARD_S_SUCCESS){err=r.error;card.reset();}}else r.error=err;std::vector<uint8_t>p;U32(p,static_cast<uint32_t>(r.error));p.insert(p.end(),r.response.begin(),r.response.end());if(!SendFrame(s,Type::ApduResponse,p))return;break;}case Type::Close:return;default:return;}}if(dec.failed())break;}}
std::atomic<SOCKET> listener{INVALID_SOCKET};
BOOL WINAPI Handler(DWORD t){if(t==CTRL_C_EVENT||t==CTRL_BREAK_EVENT||t==CTRL_CLOSE_EVENT||t==CTRL_SHUTDOWN_EVENT){SOCKET s=listener.exchange(INVALID_SOCKET);if(s!=INVALID_SOCKET){shutdown(s,SD_BOTH);closesocket(s);}return TRUE;}return FALSE;}
}
int main(){WSADATA w{};if(WSAStartup(MAKEWORD(2,2),&w)){std::fprintf(stderr,"WSAStartup failed\n");return 1;}SOCKET s=socket(AF_INET,SOCK_STREAM,IPPROTO_TCP);if(s==INVALID_SOCKET){std::fprintf(stderr,"socket: %d\n",WSAGetLastError());WSACleanup();return 1;}sockaddr_in a{};a.sin_family=AF_INET;a.sin_port=htons(kPort);a.sin_addr.s_addr=htonl(INADDR_LOOPBACK);if(bind(s,reinterpret_cast<sockaddr*>(&a),sizeof(a))||listen(s,4)){std::fprintf(stderr,"bind/listen 127.0.0.1:%u: %d\n",kPort,WSAGetLastError());closesocket(s);WSACleanup();return 1;}listener=s;SetConsoleCtrlHandler(Handler,TRUE);std::printf("PC/SC bridge listening on 127.0.0.1:%u\nRun: adb reverse localabstract:nfc-pcsc tcp:%u\n",kPort,kPort);while(listener.load()!=INVALID_SOCKET){SOCKET c=accept(s,nullptr,nullptr);if(c==INVALID_SOCKET)break;std::puts("Android HAL connected");Session(c);closesocket(c);std::puts("Android HAL disconnected");}listener=INVALID_SOCKET;WSACleanup();return 0;}
