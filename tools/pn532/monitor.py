#!/usr/bin/env python3
"""Interactive diagnostic monitor for the Blue Pill PN32 serial protocol."""

from __future__ import annotations

import argparse
import struct
import sys
import time

import serial
from serial.tools import list_ports

MAGIC = b"PN32"
VERSION = 1
MAX_PAYLOAD = 256

HELLO = 0x01
CAPABILITIES = 0x02
PING = 0x03
PONG = 0x04
DEVICE_INFO = 0x10
TARGET_PRESENT = 0x20
TARGET_LOST = 0x21
ERROR = 0x7F

NAMES = {
    CAPABILITIES: "CAPABILITIES",
    PONG: "PONG",
    DEVICE_INFO: "DEVICE_INFO",
    TARGET_PRESENT: "TARGET_PRESENT",
    TARGET_LOST: "TARGET_LOST",
    ERROR: "ERROR",
}


def crc16(data: bytes) -> int:
    crc = 0xFFFF
    for byte in data:
        crc ^= byte << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def encode(kind: int, sequence: int, payload: bytes = b"") -> bytes:
    if len(payload) > MAX_PAYLOAD:
        raise ValueError("payload exceeds protocol limit")
    header = MAGIC + bytes((VERSION, kind)) + struct.pack("<HH", sequence, len(payload))
    body = header[4:] + payload
    return header + payload + struct.pack("<H", crc16(body))


class Decoder:
    def __init__(self) -> None:
        self.buffer = bytearray()

    def feed(self, chunk: bytes):
        self.buffer.extend(chunk)
        frames = []
        while True:
            pos = self.buffer.find(MAGIC)
            if pos < 0:
                self.buffer[:] = self.buffer[-3:]
                break
            if pos:
                del self.buffer[:pos]
            if len(self.buffer) < 10:
                break
            version = self.buffer[4]
            length = struct.unpack_from("<H", self.buffer, 8)[0]
            if version != VERSION or length > MAX_PAYLOAD:
                del self.buffer[0]
                continue
            total = 12 + length
            if len(self.buffer) < total:
                break
            packet = bytes(self.buffer[:total])
            expected = struct.unpack_from("<H", packet, total - 2)[0]
            if crc16(packet[4:-2]) != expected:
                del self.buffer[0]
                continue
            kind = packet[5]
            sequence = struct.unpack_from("<H", packet, 6)[0]
            payload = packet[10:-2]
            frames.append((kind, sequence, payload))
            del self.buffer[:total]
        return frames


def describe(kind: int, sequence: int, payload: bytes) -> str:
    name = NAMES.get(kind, f"TYPE_0x{kind:02X}")
    if kind == CAPABILITIES and len(payload) >= 4:
        version, board, features = payload[0], payload[1], struct.unpack_from("<H", payload, 2)[0]
        detail = f"protocol={version} board={board} features=0x{features:04X}"
    elif kind == DEVICE_INFO and len(payload) == 5:
        status, chip, major, minor, flags = payload
        if status == 0:
            detail = (
                f"PN532 I2C probe=PASS chip=0x{chip:02X} "
                f"firmware={major}.{minor} support=0x{flags:02X}"
            )
        else:
            detail = "PN532 I2C probe=FAIL (module absent, unpowered, wrong mode, or not responding)"
    elif kind == TARGET_PRESENT and len(payload) >= 8:
        uid_length = payload[0]
        if uid_length not in (4, 7, 10) or len(payload) < uid_length + 5:
            detail = f"malformed target payload={payload.hex(' ')}"
        else:
            uid = payload[1:1 + uid_length]
            atqa = payload[1 + uid_length:3 + uid_length]
            sak = payload[3 + uid_length]
            ats_length = payload[4 + uid_length]
            if len(payload) != uid_length + 5 + ats_length:
                detail = f"malformed target payload={payload.hex(' ')}"
            else:
                ats = payload[5 + uid_length:]
                detail = f"UID={uid.hex(':').upper()} ATQA={atqa.hex().upper()} SAK=0x{sak:02X} ATS={ats.hex().upper() or 'unavailable'}"
    elif kind == TARGET_LOST and not payload:
        detail = "card removed or PN532 connection lost"
    elif kind == ERROR:
        detail = f"error_payload={payload.hex(' ')}"
    else:
        detail = f"payload={payload.hex(' ')}"
    return f"RX {name} seq={sequence}: {detail}"


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("port", nargs="?", help="COM port, e.g. COM5")
    parser.add_argument("--baud", type=int, default=115200)
    parser.add_argument("--list", action="store_true", help="list detected serial ports")
    args = parser.parse_args()

    ports = list(list_ports.comports())
    if args.list:
        for port in ports:
            print(f"{port.device}: {port.description} [{port.hwid}]")
        return 0

    if not args.port:
        parser.error("specify a serial port or use --list")

    print(f"Opening {args.port} at {args.baud} baud; STM32 USB serial + live PN532 I2C status.")
    try:
        with serial.Serial(args.port, args.baud, timeout=0.1, write_timeout=1) as port:
            time.sleep(1.5)
            port.reset_input_buffer()
            decoder = Decoder()
            sequence = 1
            port.write(encode(HELLO, sequence))
            print(f"TX HELLO seq={sequence}")
            next_ping = time.monotonic() + 5.0

            while True:
                chunk = port.read(256)
                if chunk:
                    for kind, received_sequence, payload in decoder.feed(chunk):
                        print(describe(kind, received_sequence, payload))
                if time.monotonic() >= next_ping:
                    sequence = (sequence + 1) & 0xFFFF
                    port.write(encode(PING, sequence, b"bluepill-pn532"))
                    print(f"TX PING seq={sequence}")
                    next_ping = time.monotonic() + 5.0
    except KeyboardInterrupt:
        print("\nStopped.")
        return 0
    except serial.SerialException as exc:
        print(f"Serial error: {exc}", file=sys.stderr)
        return 2


if __name__ == "__main__":
    raise SystemExit(main())