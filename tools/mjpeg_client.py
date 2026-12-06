#!/usr/bin/env python3
"""
接收 SerialLink 相机板的 MJPEG 流, 按每 N 帧保存一张 JPEG, 并统计实际帧率。

用法:
    python mjpeg_client.py                      # 每 30 帧存一张到 frames/
    python mjpeg_client.py --every 10
    python mjpeg_client.py --save-all --max 100
    python mjpeg_client.py --host 192.168.1.142

Ctrl+C 结束并打印统计。
"""

import argparse
import os
import socket
import sys
import time
import urllib.request


def iter_jpegs(host: str, timeout: float = 10.0):
    """从 /stream 里逐个解析出完整 JPEG 帧。"""
    url = f"http://{host}/stream"
    with urllib.request.build_opener(urllib.request.ProxyHandler({})).open(url, timeout=timeout) as resp:
        buf = b""
        while True:
            chunk = resp.read(4096)
            if not chunk:
                return
            buf += chunk
            while True:
                start = buf.find(b"\xff\xd8")
                if start < 0:
                    break
                end = buf.find(b"\xff\xd9", start + 2)
                if end < 0:
                    buf = buf[start:]
                    break
                yield buf[start:end + 2]
                buf = buf[end + 2:]


def main() -> int:
    ap = argparse.ArgumentParser()
    ap.add_argument("--host", default="192.168.1.142")
    ap.add_argument("--every", type=int, default=30, help="每 N 帧保存一张")
    ap.add_argument("--outdir", default="frames")
    ap.add_argument("--max", type=int, default=0, help="最多保存多少张 (0=不限)")
    ap.add_argument("--save-all", action="store_true", help="保存每一帧 (等价 --every 1)")
    args = ap.parse_args()

    every = 1 if args.save_all else max(1, args.every)
    os.makedirs(args.outdir, exist_ok=True)

    print(f"连接 http://{args.host}/stream ... (Ctrl+C 结束)")
    n = 0
    saved = 0
    t0 = time.time()

    try:
        for jpg in iter_jpegs(args.host):
            n += 1
            if n % every == 1:
                name = os.path.join(args.outdir, f"frame_{saved:04d}.jpg")
                with open(name, "wb") as f:
                    f.write(jpg)
                saved += 1
                dt = time.time() - t0
                fps = n / dt if dt > 0 else 0
                print(f"[{saved:4d}] {name}  {len(jpg)} 字节  已收 {n} 帧  ~{fps:.1f} fps")
                if args.max and saved >= args.max:
                    print("达到 --max, 退出")
                    break
    except KeyboardInterrupt:
        print("\n用户中断")
    except (socket.timeout, urllib.error.URLError, OSError) as e:
        print(f"连接失败: {e}")
        print("请确认已连接板子的 Wi-Fi 热点 (默认 SerialLink-CAM / 12345678)")
        return 1
    finally:
        dt = time.time() - t0
        if dt > 0:
            print(f"共计 {n} 帧 / {dt:.1f}s = {n / dt:.2f} fps, 保存 {saved} 张")
    return 0


if __name__ == "__main__":
    sys.exit(main())
