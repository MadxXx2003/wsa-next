#!/usr/bin/env python3
"""Serve only the local WSA-Next manifest and catalog over loopback HTTP."""
from __future__ import annotations
import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

class Handler(BaseHTTPRequestHandler):
    root: Path

    def _send_file(self, head_only: bool = False) -> None:
        path = urlsplit(self.path).path
        if path not in ("/wsa-next/manifest.json", "/wsa-next/manifest.cat"):
            self.send_error(404, "Only manifest.json and manifest.cat are served")
            return
        file_path = self.root / path.lstrip("/")
        if not file_path.is_file():
            self.send_error(404, "Generate the local manifest and catalog first")
            return
        size = file_path.stat().st_size
        self.send_response(200)
        self.send_header("Content-Type", "application/json" if path.endswith(".json") else "application/vnd.ms-pki.catalog")
        self.send_header("Content-Length", str(size))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if not head_only:
            with file_path.open("rb") as stream:
                while True:
                    chunk = stream.read(1024 * 1024)
                    if not chunk:
                        break
                    self.wfile.write(chunk)

    def do_GET(self) -> None:
        self._send_file()

    def do_HEAD(self) -> None:
        self._send_file(head_only=True)

    def log_message(self, fmt: str, *args: object) -> None:
        print(f"[http] {self.address_string()} - {fmt % args}")

def main() -> None:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--directory", type=Path, default=Path(__file__).resolve().parents[1] / "out" / "local-server",
                        help="folder containing the wsa-next subdirectory")
    parser.add_argument("--host", default="127.0.0.1", help="loopback only by default")
    parser.add_argument("--port", type=int, default=80, help="port 80 matches Config::kLocalManifest")
    args = parser.parse_args()
    root = args.directory.resolve()
    for relative in ("wsa-next/manifest.json", "wsa-next/manifest.cat"):
        if not (root / relative).is_file():
            parser.error(f"missing {root / relative}; run make-local-manifest.ps1 first")
    Handler.root = root
    server = ThreadingHTTPServer((args.host, args.port), Handler)
    print(f"Serving http://{args.host}:{args.port}/wsa-next/manifest.json")
    print("Only manifest.json and manifest.cat are exposed. Press Ctrl+C to stop.")
    try:
        server.serve_forever()
    except KeyboardInterrupt:
        print("\nStopping local manifest server.")
    finally:
        server.server_close()

if __name__ == "__main__":
    main()
