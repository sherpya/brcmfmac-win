#!/usr/bin/env python3
# SPDX-License-Identifier: ISC
"""Serve a single-stream HTTP throughput test for legacy browsers on the LAN."""

import argparse
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import parse_qs, urlsplit

PAGE = Path(__file__).with_suffix(".html").read_bytes()
MAX_SIZE = 4 * 1024 * 1024
BLOCK = b"x" * 65536


class SpeedTest(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    timeout = 45

    def headers_for(self, size, content_type):
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(size))
        self.send_header("Cache-Control", "no-store, no-cache, no-transform")
        self.send_header("Pragma", "no-cache")
        self.end_headers()

    def do_GET(self):
        url = urlsplit(self.path)
        if url.path == "/":
            self.headers_for(len(PAGE), "text/html; charset=utf-8")
            self.wfile.write(PAGE)
            return
        if url.path != "/download":
            self.send_error(404)
            return
        size = parse_qs(url.query).get("bytes", [""])[0]
        if not size.isascii() or not size.isdecimal() or len(size) > 7 or not 1 <= int(size) <= MAX_SIZE:
            self.send_error(400)
            return
        remaining = int(size)
        self.headers_for(remaining, "text/plain; charset=us-ascii")
        while remaining:
            chunk = BLOCK[: min(len(BLOCK), remaining)]
            self.wfile.write(chunk)
            remaining -= len(chunk)

    def do_POST(self):
        if urlsplit(self.path).path != "/upload":
            self.send_error(404)
            return
        size = self.headers.get("Content-Length", "")
        if not size.isascii() or not size.isdecimal() or len(size) > 7 or not 1 <= int(size) <= MAX_SIZE:
            self.send_error(400)
            return
        remaining = int(size)
        while remaining:
            chunk = self.rfile.read(min(len(BLOCK), remaining))
            if not chunk:
                self.close_connection = True
                return
            remaining -= len(chunk)
        reply = size.encode("ascii")
        self.headers_for(len(reply), "text/plain; charset=us-ascii")
        self.wfile.write(reply)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--bind", default="0.0.0.0", help="IPv4 address to listen on (default: %(default)s)")
    parser.add_argument("--port", type=int, default=8765)
    args = parser.parse_args()
    with ThreadingHTTPServer((args.bind, args.port), SpeedTest) as server:
        host = "<host-LAN-IP>" if args.bind == "0.0.0.0" else args.bind
        print(f"Open http://{host}:{server.server_port}/ in the test browser.", flush=True)
        server.serve_forever()
