#!/usr/bin/env python3
"""PN32 v2 diagnostic: discover one NFC-A target, then test deselect/select/deselect.

Run: py -m pip install pyserial
     py tools/pn532/target_lifecycle_test.py COM10
Close the NFC bridge and every other program using the serial port first.
"""
import argparse
import sys
import time

try:
    import serial
except ImportError:
    print("Install dependency: py -m pip install pyserial", file=sys.stderr)
    raise SystemExit(2)

MAGIC = b"PN32"
VERSION = 2
HELLO, CAPS, POLL, POLL_ACK, DEVICE = 1, 2, 5, 6, 0x10
TARGET, LOST, RELEASE_REQ, RELEASE_RESP, ERROR = 0x20, 0x21, 0x38, 0x39, 0x7F


def crc16(data):
    crc = 0xFFFF
    for value in data:
        crc ^= value << 8
        for _ in range(8):
            crc = ((crc << 1) ^ 0x1021) & 0xFFFF if crc & 0x8000 else (crc << 1) & 0xFFFF
    return crc


def packet(kind, seq, payload=b""):
    body = bytes((VERSION, kind)) + seq.to_bytes(2, "little") + len(payload).to_bytes(2, "little") + payload
    return MAGIC + body + crc16(body).to_bytes(2, "little")


class Link:
    def __init__(self, port, verbose=False):
        self.ser = serial.Serial(port, 115200, timeout=0.1, write_timeout=2)
        self.ser.dtr = True
        self.ser.rts = True
        self.buf = bytearray()
        self.seq = 1
        self.verbose = verbose

    def close(self):
        self.ser.close()

    def send(self, kind, payload=b""):
        seq = self.seq
        self.seq = (self.seq + 1) & 0xFFFF or 1
        self.ser.write(packet(kind, seq, payload))
        self.ser.flush()
        if self.verbose:
            print(f"TX type=0x{kind:02X} seq={seq} payload={payload.hex(' ').upper() or '-'}")
        return seq

    def recv(self, deadline):
        while time.monotonic() < deadline:
            chunk = self.ser.read(128)
            if chunk:
                self.buf.extend(chunk)
            start = self.buf.find(MAGIC)
            if start < 0:
                keep = min(3, len(self.buf))
                if len(self.buf) > keep:
                    del self.buf[:-keep]
                time.sleep(0.005)
                continue
            if start:
                del self.buf[:start]
            if len(self.buf) < 12:
                time.sleep(0.005)
                continue
            ver, kind = self.buf[4], self.buf[5]
            seq = int.from_bytes(self.buf[6:8], "little")
            size = int.from_bytes(self.buf[8:10], "little")
            if ver != VERSION or size > 256:
                del self.buf[0]
                continue
            total = 12 + size
            if len(self.buf) < total:
                time.sleep(0.005)
                continue
            raw = bytes(self.buf[:total])
            if crc16(raw[4:-2]) != int.from_bytes(raw[-2:], "little"):
                if self.verbose:
                    print("Discarded frame with bad CRC", file=sys.stderr)
                del self.buf[0]
                continue
            del self.buf[:total]
            payload = raw[10:-2]
            if self.verbose:
                print(f"RX type=0x{kind:02X} seq={seq} payload={payload.hex(' ').upper() or '-'}")
            return kind, seq, payload
        return None

    def wait(self, types, timeout=5, seq=None):
        end = time.monotonic() + timeout
        while time.monotonic() < end:
            item = self.recv(end)
            if item is None:
                break
            kind, got_seq, data = item
            if kind == ERROR:
                raise RuntimeError(f"STM32 ERROR: {data.hex(' ').upper()}")
            if kind in types and (seq is None or seq == got_seq):
                return data
            if kind == LOST:
                print("TARGET_LOST")
            elif kind == TARGET:
                print("Unsolicited TARGET_PRESENT: " + data.hex(" ").upper())
        raise TimeoutError("Timed out waiting for STM32 response")

    def command(self, kind, payload, response, timeout=5):
        seq = self.send(kind, payload)
        return self.wait({response}, timeout, seq)


def parse_inventory(data):
    print("TARGET_PRESENT raw: " + data.hex(" ").upper())
    if len(data) < 2 or data[0] != 3:
        raise RuntimeError("Expected TARGET_PRESENT inventory version 3")
    count, pos, found = data[1], 2, []
    for index in range(count):
        if pos + 3 > len(data):
            raise RuntimeError("Truncated target header")
        tg, poll_type, size = data[pos:pos + 3]
        pos += 3
        if pos + size > len(data):
            raise RuntimeError("Truncated target record")
        raw = data[pos:pos + size]
        pos += size
        print(f"Target {index + 1}: Tg={tg}, pollType=0x{poll_type:02X}, raw={raw.hex(' ').upper()}")
        if poll_type in (0x10, 0x20) and len(raw) >= 5:
            uid_len = raw[4]
            if 5 + uid_len <= len(raw):
                print(f"  ATQA={raw[1:3].hex(':').upper()} SAK=0x{raw[3]:02X} UID={raw[5:5+uid_len].hex(':').upper()}")
                ats = raw[5 + uid_len:]
                print("  ATS=" + (ats.hex(" ").upper() if ats else "not present in record"))
        found.append((tg, poll_type))
    if pos != len(data):
        print(f"WARNING: {len(data)-pos} trailing bytes")
    return found


def lifecycle(link, tg, operation, label):
    data = link.command(RELEASE_REQ, bytes((tg, operation)), RELEASE_RESP)
    if len(data) != 2:
        raise RuntimeError(f"{label}: malformed response {data.hex()}")
    status, failure = data
    suffix = f" (PN532 raw status 0x{failure & 0x7F:02X})" if failure & 0x80 else ""
    print(f"{label}: status={status}, failureCode=0x{failure:02X}{suffix}")
    return status == 0


def main():
    ap = argparse.ArgumentParser(description="PN32 v2 PN532 target lifecycle test")
    ap.add_argument("port", nargs="?", default="COM10")
    ap.add_argument("--wait", type=int, default=120, help="card detection timeout in seconds")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()
    link = None
    tg = None
    try:
        print(f"Opening {args.port} at 115200, 8-N-1...")
        link = Link(args.port, args.verbose)
        time.sleep(1.5)
        link.ser.reset_input_buffer()
        print("Sending PN32 v2 HELLO...")
        link.send(HELLO)
        caps = device = None
        end = time.monotonic() + 8
        while time.monotonic() < end and (caps is None or device is None):
            item = link.recv(end)
            if item is None:
                break
            kind, _, data = item
            if kind == CAPS:
                caps = data
                print("CAPABILITIES: " + data.hex(" ").upper())
            elif kind == DEVICE:
                device = data
                if len(data) >= 5:
                    print(f"DEVICE_INFO: {'ready' if data[0] == 0 else 'NOT READY'}, chip=0x{data[1]:02X}, firmware={data[2]}.{data[3]}, support=0x{data[4]:02X}")
        if caps is None or device is None or len(device) < 5:
            raise RuntimeError("Missing valid CAPABILITIES/DEVICE_INFO")
        if device[0] != 0:
            raise RuntimeError("PN532 is not ready")
        print("\nEnable generic NFC-A polling (type 0x00, frequency 1, 500 ms)...")
        ack = link.command(POLL, bytes((1, 1, 0xF4, 0x01, 0x00, 0x01)), POLL_ACK)
        if len(ack) != 2 or ack[0] != 1:
            raise RuntimeError(f"Polling was not enabled: {ack.hex()}")
        print(f"Polling enabled; configured types={ack[1]}. Present one card.")
        end = time.monotonic() + args.wait
        inventory = None
        while time.monotonic() < end:
            item = link.recv(min(end, time.monotonic() + 1))
            if item is None:
                continue
            kind, _, data = item
            if kind == TARGET:
                inventory = parse_inventory(data)
                if inventory:
                    break
            elif kind == LOST:
                print("TARGET_LOST")
            elif kind == ERROR:
                raise RuntimeError("STM32 error: " + data.hex())
        if not inventory:
            raise TimeoutError("No card detected")
        selected = next((entry for entry in inventory if entry[1] in (0x10, 0x20)), None)
        if selected is None:
            raise RuntimeError("Found a card, but not an NFC-A poll result (0x10/0x20)")
        tg = selected[0]
        print(f"\nStop discovery; testing Tg={tg}...")
        ack = link.command(POLL, bytes((0, 1, 0xF4, 0x01, 0x00, 0x01)), POLL_ACK)
        print(f"Polling stopped; enabled={bool(ack[0])}")
        print("\n1) InDeselect(Tg) [NCI Sleep]")
        deselect1 = lifecycle(link, tg, 1, "InDeselect #1")
        print("2) InSelect(Tg) [reselect]")
        select = lifecycle(link, tg, 4, "InSelect")
        deselect2 = False
        if select:
            print("3) InDeselect(Tg) [after reselect]")
            deselect2 = lifecycle(link, tg, 1, "InDeselect #2")
        else:
            print("3) Skipped: InSelect failed.")
        print("\nRESULT:")
        if deselect1 and select and deselect2:
            print("PASS: deselect -> select -> deselect succeeded.")
        elif not deselect1 and select:
            print("InDeselect failed but InSelect succeeded: target context remains addressable.")
        elif not deselect1 and not select:
            print("Both failed: investigate AutoPoll target initialization/Tg lifecycle.")
        elif deselect1 and not select:
            print("Deselect worked but reselect failed: investigate retained target/InSelect.")
        else:
            print("First deselect and reselect worked; second deselect failed.")
        print("No APDUs sent; no card data written.")
        return 0
    except KeyboardInterrupt:
        print("\nInterrupted.")
        return 130
    except Exception as exc:
        print(f"\nTEST FAILED: {exc}", file=sys.stderr)
        return 1
    finally:
        if link is not None:
            if tg is not None:
                try:
                    print("\nCleanup: InRelease(Tg=0) [release all]")
                    lifecycle(link, 0, 0, "Cleanup")
                except Exception as exc:
                    print(f"Cleanup warning: {exc}", file=sys.stderr)
            link.close()


if __name__ == "__main__":
    raise SystemExit(main())
