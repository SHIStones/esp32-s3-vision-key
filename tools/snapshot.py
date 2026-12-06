#!/usr/bin/env python3
"""
从 SerialLink 相机板抓取一张 JPEG 快照。

用法:
    python snapshot.py                    # 保存到 snapshot.jpg
    python snapshot.py out.jpg            # 指定文件名
    python snapshot.py out.jpg 192.168.1.142   # 板子 IP 见串口日志
"""

import os
import sys
import socket
import urllib.request

DEFAULT_HOST = "192.168.1.142"   # STA 模式由路由器分配; 串口日志会打印实际 IP

# 板子在局域网内, 不能走系统代理(本机常设 HTTP_PROXY), 一律直连
_OPENER = urllib.request.build_opener(urllib.request.ProxyHandler({}))


def grab(host: str, timeout: float = 5.0) -> bytes:
    url = f"http://{host}/snapshot"
    with _OPENER.open(url, timeout=timeout) as resp:
        if resp.status != 200:
            raise RuntimeError(f"HTTP {resp.status}")
        data = resp.read()
    return data


def main() -> int:
    out = sys.argv[1] if len(sys.argv) > 1 else "snapshot.jpg"
    host = sys.argv[2] if len(sys.argv) > 2 else DEFAULT_HOST

    try:
        data = grab(host)
    except (socket.timeout, urllib.error.URLError, OSError) as e:
        print(f"连接 {host} 失败: {e}")
        print("请确认板子已上电、电脑与板子在同一局域网 (IP 见串口日志, 或 http://esp32cam.local/)")
        return 1

    if len(data) < 4 or data[0] != 0xFF or data[1] != 0xD8:
        print(f"返回数据不是 JPEG 头 (前 4 字节: {data[:4].hex()})")
        return 2

    parent = os.path.dirname(os.path.abspath(out))
    if parent and not os.path.isdir(parent):
        os.makedirs(parent, exist_ok=True)

    with open(out, "wb") as f:
        f.write(data)
    print(f"已保存 {out} ({len(data)} 字节)")
    return 0


if __name__ == "__main__":
    sys.exit(main())
