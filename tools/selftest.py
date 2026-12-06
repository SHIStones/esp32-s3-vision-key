#!/usr/bin/env python3
"""
离线自检: 不需要硬件, 验证 HTTP 协议与两个客户端工具是否可用。

流程: 启动 mock 摄像头服务 -> 抓快照 -> 校验 JPEG 头尾 -> 收 MJPEG 若干帧 -> 统计帧率。

用法:
    python selftest.py
"""

import json
import os
import socket
import subprocess
import sys
import tempfile
import time
import urllib.request

HERE = os.path.dirname(os.path.abspath(__file__))


def free_port() -> int:
    with socket.socket() as s:
        s.bind(("127.0.0.1", 0))
        return s.getsockname()[1]


def wait_port(port: int, timeout: float = 10.0) -> bool:
    end = time.time() + timeout
    while time.time() < end:
        try:
            with socket.create_connection(("127.0.0.1", port), 0.5):
                return True
        except OSError:
            time.sleep(0.1)
    return False


def main() -> int:
    frame = os.path.join(HERE, "test_frame.jpg")
    if not os.path.isfile(frame):
        print(f"缺少测试素材 {frame}")
        return 2

    port = free_port()
    srv = subprocess.Popen(
        [sys.executable, os.path.join(HERE, "mock_stream_server.py"),
         "--port", str(port), "--fps", "20"],
        cwd=HERE, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    host = f"127.0.0.1:{port}"
    ok = True

    try:
        if not wait_port(port):
            print("mock 服务启动失败")
            return 3

        # 1. /api/info
        with urllib.request.urlopen(f"http://{host}/api/info", timeout=5) as r:
            info = r.read().decode()
        print(f"[1/3] /api/info -> {info}")
        ok &= json.loads(info).get("width") == 640

        # 2. /snapshot
        out = os.path.join(tempfile.gettempdir(), "cam_selftest_snapshot.jpg")
        subprocess.run([sys.executable, os.path.join(HERE, "snapshot.py"), out, host],
                       check=True, cwd=HERE)
        with open(out, "rb") as f:
            d = f.read()
        good = d[:2] == b"\xff\xd8" and d[-2:] == b"\xff\xd9"
        print(f"[2/3] 快照 {len(d)} 字节, JPEG 头尾 {'正确' if good else '错误'}")
        ok &= good

        # 3. /stream
        frames_dir = os.path.join(tempfile.gettempdir(), "cam_selftest_frames")
        r = subprocess.run(
            [sys.executable, os.path.join(HERE, "mjpeg_client.py"),
             "--host", host, "--every", "5", "--max", "3", "--outdir", frames_dir],
            capture_output=True, text=True, cwd=HERE)
        print(r.stdout.strip())
        ok &= r.returncode == 0 and "fps" in r.stdout
        saved = [f for f in os.listdir(frames_dir) if f.endswith(".jpg")]
        all_ok = True
        for name in saved:
            with open(os.path.join(frames_dir, name), "rb") as fh:
                if fh.read(2) != b"\xff\xd8":
                    all_ok = False
        print(f"[3/3] MJPEG 保存 {len(saved)} 张, JPEG 头全部正确: {all_ok}")
        ok &= len(saved) == 3 and all_ok
    finally:
        srv.terminate()
        try:
            srv.wait(timeout=5)
        except subprocess.TimeoutExpired:
            srv.kill()

    print("\n结果:", "PASS" if ok else "FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())