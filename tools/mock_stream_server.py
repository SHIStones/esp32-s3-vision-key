#!/usr/bin/env python3
"""
本机 mock 摄像头服务 —— 没有硬件时用它验证 tools/snapshot.py 与 tools/mjpeg_client.py。

接口与固件保持一致:
    GET /           预览页
    GET /stream     multipart/x-mixed-replace MJPEG (循环发送 test_frame.jpg)
    GET /snapshot   单张 JPEG
    GET /api/info   JSON

用法:
    python mock_stream_server.py --port 8080 --fps 15
"""

import argparse
import json
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

BOUNDARY = b"frame"


def load_frame(path: str) -> bytes:
    with open(path, "rb") as f:
        data = f.read()
    assert data[:2] == b"\xff\xd8" and data[-2:] == b"\xff\xd9", "不是 JPEG 文件"
    return data


class Handler(BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"
    frame = b""
    fps = 15
    sent = 0
    t0 = time.time()

    def log_message(self, fmt, *args):
        print("[mock] " + fmt % args)

    def do_GET(self):
        path = self.path.split("?")[0]
        if path == "/":
            body = b"<html><body><h1>mock camera</h1><img src='/stream'></body></html>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif path == "/snapshot":
            self.send_response(200)
            self.send_header("Content-Type", "image/jpeg")
            self.send_header("Content-Length", str(len(self.frame)))
            self.end_headers()
            self.wfile.write(self.frame)
        elif path == "/api/info":
            dt = max(1e-6, time.time() - Handler.t0)
            body = json.dumps({
                "module": "mock", "sensor": "none", "format": "JPEG",
                "width": 640, "height": 480, "frames": Handler.sent,
                "dropped": 0, "fps": round(Handler.sent / dt, 2),
                "last_len": len(self.frame), "uptime_s": int(dt),
            }).encode()
            self.send_response(200)
            self.send_header("Content-Type", "application/json")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
        elif path == "/stream":
            self.send_response(200)
            self.send_header("Content-Type",
                             "multipart/x-mixed-replace;boundary=" + BOUNDARY.decode())
            self.send_header("Cache-Control", "no-store")
            self.send_header("Transfer-Encoding", "chunked")
            self.end_headers()
            period = 1.0 / max(1, Handler.fps)
            try:
                while True:
                    part = (b"--" + BOUNDARY + b"\r\nContent-Type: image/jpeg\r\n"
                            b"Content-Length: " + str(len(self.frame)).encode() + b"\r\n\r\n")
                    payload = part + self.frame + b"\r\n"
                    self.wfile.write(("%X\r\n" % len(payload)).encode() + payload + b"\r\n")
                    Handler.sent += 1
                    time.sleep(period)
            except (BrokenPipeError, ConnectionResetError):
                pass
        else:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", type=int, default=8080)
    ap.add_argument("--fps", type=int, default=15)
    ap.add_argument("--frame", default="test_frame.jpg")
    args = ap.parse_args()

    Handler.frame = load_frame(args.frame)
    Handler.fps = args.fps
    print(f"mock 服务启动: http://127.0.0.1:{args.port}/  帧 {len(Handler.frame)} 字节, {args.fps} fps")
    ThreadingHTTPServer(("127.0.0.1", args.port), Handler).serve_forever()
    return 0


if __name__ == "__main__":
    raise SystemExit(main())