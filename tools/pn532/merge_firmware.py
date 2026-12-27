#!/usr/bin/env python3
"""Merge the custom USB updater and offset application into one UART-flashable image."""
from pathlib import Path
import argparse

BOOT_BYTES = 8192
FLASH_BYTES = 64 * 1024
APP_BYTES = FLASH_BYTES - BOOT_BYTES

def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("--bootloader", required=True, type=Path)
    parser.add_argument("--application", required=True, type=Path)
    parser.add_argument("--output", required=True, type=Path)
    args = parser.parse_args()

    boot = args.bootloader.read_bytes()
    app = args.application.read_bytes()
    if not boot or len(boot) > BOOT_BYTES:
        raise SystemExit(f"Updater must be 1..{BOOT_BYTES} bytes; got {len(boot)}")
    if len(app) < 8 or len(app) > APP_BYTES:
        raise SystemExit(f"Application must be 8..{APP_BYTES} bytes; got {len(app)}")
    image = boot + b"\xff" * (BOOT_BYTES - len(boot)) + app
    if len(image) > FLASH_BYTES:
        raise SystemExit("Combined image exceeds configured 64 KiB STM32F103C8 flash")
    args.output.parent.mkdir(parents=True, exist_ok=True)
    args.output.write_bytes(image)
    print(f"Created {args.output}: updater={len(boot)} B, app={len(app)} B, total={len(image)} B")

if __name__ == "__main__":
    main()
