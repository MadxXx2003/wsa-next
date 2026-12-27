#pragma once
#include <Arduino.h>
#include <stdint.h>
namespace Pn532Wire {
static constexpr uint8_t kVersion=2;
static constexpr size_t kMaxPayload=256;
static constexpr uint8_t kMagic[4]={'P','N','3','2'};
enum class Type:uint8_t {
 Hello=0x01, Capabilities=0x02, Ping=0x03, Pong=0x04, PollControl=0x05, PollControlAck=0x06, DeviceInfo=0x10,
 TargetPresent=0x20, TargetLost=0x21, ApduRequest=0x30, ApduResponse=0x31,
 FrameRequest=0x32, FrameResponse=0x33,
 DepActivateRequest=0x34, DepActivateResponse=0x35,
 DepDataRequest=0x36, DepDataResponse=0x37,
 DepReleaseRequest=0x38, DepReleaseResponse=0x39,
 BootloaderRequest=0x40, BootloaderResponse=0x41,
 Error=0x7F
};
struct Frame { Type type{}; uint16_t sequence=0; uint16_t length=0; uint8_t payload[kMaxPayload]{}; };
uint16_t Crc16(const uint8_t* data,size_t length);
bool Send(Print& serial,Type type,uint16_t sequence,const uint8_t* payload,uint16_t length);
bool Receive(Stream& serial,Frame& frame);
}