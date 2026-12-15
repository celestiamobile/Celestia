"""Run httptexture-native against loopback; no app or external server required."""

import argparse
from collections import Counter
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
import struct
import subprocess
import tempfile
import threading
import time
import zlib


def png(width=64):
    def chunk(name, data):
        return (struct.pack(">I", len(data)) + name + data
                + struct.pack(">I", zlib.crc32(name + data)))

    scanline = b"\0" + bytes((20, 80, 160, 255)) * width
    return (b"\x89PNG\r\n\x1a\n"
            + chunk(b"IHDR", struct.pack(">IIBBBBB", width, 64, 8, 6, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(scanline * 64))
            + chunk(b"IEND", b""))


class Handler(BaseHTTPRequestHandler):
    def log_message(self, *_):
        pass

    def do_GET(self):
        self.server.requests[self.path] += 1
        if self.path == "/map.png?version=1" and self.headers.get("If-None-Match") == '"v1"':
            self.send_response(304)
            self.send_header("Cache-Control", "max-age=0")
            self.send_header("ETag", '"v1"')
            self.end_headers()
            self.server.revalidated = True
            return
        if self.path in ("/tiles/v1/level1/tx_0_0.png", "/tiles/v1/level2/tx_7_3.png"):
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if self.path == "/earth.ctx":
            body = ('VirtualTexture { BaseSplit 0 TileSize 64 Levels 3 TileType "png" '
                    f'ImageDirectory "http://127.0.0.1:{self.server.server_port}/tiles/v1"'
                    ' }').encode()
        elif self.path == "/tiles/v1/level2/tx_3_1.png" and self.server.requests[self.path] == 1:
            # Decodable, but unusable as a VT tile. The same VT must retry.
            body = png(63)
        else:
            if "/level2/" in self.path:
                time.sleep(0.06)
            body = self.server.image
        self.send_response(200)
        self.send_header("Content-Type", "application/octet-stream")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "max-age=0" if self.path == "/map.png?version=1"
                         else "max-age=3600")
        self.send_header("ETag", '"v1"')
        self.end_headers()
        self.wfile.write(body)


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("binary", type=Path)
    args = parser.parse_args()
    with tempfile.TemporaryDirectory(prefix="celestia-native-http-") as directory:
        with ThreadingHTTPServer(("127.0.0.1", 0), Handler) as server:
            server.requests = Counter()
            server.revalidated = False
            server.image = png()
            thread = threading.Thread(target=server.serve_forever)
            thread.start()
            try:
                subprocess.run([args.binary.resolve(),
                                f"http://127.0.0.1:{server.server_port}", directory],
                               check=True, timeout=40)
            finally:
                server.shutdown()
                thread.join()
            repeated = {"/map.png?version=1": 2, "/tiles/v1/level1/tx_0_0.png": 2,
                        "/tiles/v1/level2/tx_7_3.png": 2, "/tiles/v1/level2/tx_3_1.png": 3,
                        "/image?id=1": 2}
            assert all(server.requests[path] == n for path, n in repeated.items()), server.requests
            assert server.requests["/tiles/v1/level2/tx_0_0.png"] == 1, server.requests
            assert server.requests["/earth.ctx"] == 1, server.requests
            assert server.revalidated, server.requests
            assert all(count == 1 for path, count in server.requests.items()
                       if path not in repeated), server.requests
            print(f"Loopback request deduplication passed ({len(server.requests)} assets)")


if __name__ == "__main__":
    main()
