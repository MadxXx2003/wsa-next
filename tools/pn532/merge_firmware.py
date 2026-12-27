#!/usr/bin/env python3
"""Merge updater + offset application + validity record into a UART-flashable image."""
from pathlib import Path
import argparse
import zlib

BOOT_BYTES = 22528
PAGE_BYTES = 1024
APP_START = BOOT_BYTES

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bootloader", required=True, type=Path)
    parser.add_argument("--application", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    parser.add_argument("--flash-kib", required=True, choices=(64, 128), type=int,
                        help="physical flash capacity selected for the first-flash image")
    args = parser.parse_args()

    flash_bytes = args.flash_kib * 1024
    metadata_offset = flash_bytes - PAGE_BYTES
    app_bytes = metadata_offset - APP_START

    boot = args.bootloader.read_bytes()
    app = args.application.read_bytes()
    if not boot or len(boot) > BOOT_BYTES:
        raise SystemExit(f"Updater must be 1..{BOOT_BYTES} bytes; got {len(boot)}")
    if len(app) < 8 or len(app) > app_bytes or len(app) & 1:
        raise SystemExit(f"Application must be even-sized, 8..{app_bytes} bytes; got {len(app)}")

    stack = int.from_bytes(app[0:4], "little")
    reset = int.from_bytes(app[4:8], "little")
    if not (0x20000000 <= stack <= 0x20005000):
        raise SystemExit(f"Invalid application initial stack pointer: 0x{stack:08X}")
    if not (reset & 1 and 0x08005800 <= (reset & ~1) < 0x08000000 + APP_START + len(app)):
        raise SystemExit(f"Invalid application reset vector: 0x{reset:08X}")

    image_crc = zlib.crc32(app) & 0xFFFFFFFF
    metadata = b"WSA1" + len(app).to_bytes(4, "little") + image_crc.to_bytes(4, "little")
    metadata += (zlib.crc32(metadata) & 0xFFFFFFFF).to_bytes(4, "little")
    image = (boot + b"\\xff" * (BOOT_BYTES - len(boot)) + app
             + b"\\xff" * (metadata_offset - APP_START - len(app))
             + metadata + b"\\xff" * (PAGE_BYTES - len(metadata)))
    if len(image) != flash_bytes:
        raise SystemExit(f"Internal layout error: expected {flash_bytes}, got {len(image)}")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    print(f"Created {args.output}: flash={args.flash_kib} KiB, updater={len(boot)} B, "
          f"app={len(app)} B, metadata=16 B, total={len(image)} B")

if __name__ == "__main__":
    main()
