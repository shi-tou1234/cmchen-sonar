#!/usr/bin/env python3
"""test_request_deadline.py —— "正文缓慢到达"的行为判据（请求绝对期限）。

背景：webserver.c 的 REQUEST_DEADLINE_MS 注释承诺"连接建立到读完头+体"的
10 秒绝对期限。但若只有头部循环查期限、正文循环不查，客户端只要每 29 秒喂
1 个字节（SO_RCVTIMEO 每字节重置），就能把单线程主循环无限拖住——状态查询、
停止扫描全被堵在门口。这个脚本真的把服务跑起来（无窗口），用慢速正文去打它：

  ① 声明 Content-Length: 4096，然后每 0.3s 只发 1 字节；
  ② 连接必须在 10s 期限后不久被服务端关掉（8.5s ~ 14s 之间）；
  ③ 关掉之后立刻能拿到 /api/ping 的 200 —— 证明主循环已被释放。

如果正文循环没有期限，① 会一直写到 20s 也不见断开，脚本判红。

用法：python tools/test_request_deadline.py [exe 路径]
退出码：0=通过。全程 DS_NO_OPEN=1，不开浏览器、不碰 WebView2。
"""
import os
import queue
import re
import socket
import subprocess
import sys
import tempfile
import threading
import time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))


def find_exe():
    if len(sys.argv) > 1:
        return os.path.abspath(sys.argv[1])
    for name in ("cmchen-sonar.exe", "cmchen-sonar"):
        p = os.path.join(ROOT, "build", name)
        if os.path.isfile(p):
            return p
    raise SystemExit("找不到 build/cmchen-sonar(.exe)，先构建")


def read_serve_line(proc, timeout=20.0):
    """从 stdout 里捞 'SERVE http://127.0.0.1:PORT/?t=TOKEN'。
    Windows 下管道不能 select，开一条读线程把行塞进队列。"""
    q = queue.Queue()

    def pump():
        for line in proc.stdout:
            q.put(line)

    threading.Thread(target=pump, daemon=True).start()
    end = time.monotonic() + timeout
    while time.monotonic() < end:
        try:
            line = q.get(timeout=0.2)
        except queue.Empty:
            if proc.poll() is not None:
                raise SystemExit("服务进程提前退出（rc=%s）" % proc.returncode)
            continue
        m = re.search(r"127\.0\.0\.1:(\d+)/\?t=([0-9a-f]{32})", line)
        if m:
            return int(m.group(1)), m.group(2)
    raise SystemExit("20s 内没等到 SERVE 行")


def http_get(port, token, path, timeout=5.0):
    with socket.create_connection(("127.0.0.1", port), timeout=timeout) as s:
        s.settimeout(timeout)
        req = ("GET %s HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nX-Ds-Token: %s\r\n"
               "Connection: close\r\n\r\n" % (path, port, token))
        s.sendall(req.encode("ascii"))
        buf = b""
        while True:
            chunk = s.recv(65536)
            if not chunk:
                break
            buf += chunk
    head, _, body = buf.partition(b"\r\n\r\n")
    status = int(head.split(b" ")[1]) if head.startswith(b"HTTP/") else 0
    return status, body


def main():
    exe = find_exe()
    tmp = tempfile.mkdtemp(prefix="ds_reqdeadline_")
    env = dict(os.environ)
    env["DS_NO_OPEN"] = "1"
    env["DS_SERVE_PRINT_TOKEN"] = "1"
    env.pop("DS_WEB_DEV", None)
    proc = subprocess.Popen([exe, "--serve", "--port", "0"], cwd=tmp, env=env,
                            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
                            text=True, encoding="utf-8", errors="replace", bufsize=1)
    fails = []

    def check(name, ok, detail=""):
        print(("PASS " if ok else "FAIL ") + name + ((" :: " + detail) if not ok else ""))
        if not ok:
            fails.append(name)

    try:
        port, token = read_serve_line(proc)

        # 对照：普通 GET 必须正常（证明服务确实起来了、令牌有效）
        st, body = http_get(port, token, "/api/ping")
        check("ping_before", st == 200 and b'"ok":1' in body, "status=%s body=%r" % (st, body[:80]))

        # 慢速正文：头立刻发完，body 每 0.3s 一个字节
        sock = socket.create_connection(("127.0.0.1", port), timeout=20.0)
        hdr = ("POST /api/ping HTTP/1.1\r\nHost: 127.0.0.1:%d\r\nX-Ds-Token: %s\r\n"
               "Content-Type: application/json\r\nContent-Length: 4096\r\n\r\n" % (port, token))
        t0 = time.monotonic()
        sock.sendall(hdr.encode("ascii"))
        closed_at = None
        try:
            while time.monotonic() - t0 < 20.0:
                try:
                    sock.sendall(b"x")
                except OSError:
                    closed_at = time.monotonic() - t0
                    break
                time.sleep(0.3)
                try:
                    sock.settimeout(0.05)
                    if sock.recv(1) == b"":
                        closed_at = time.monotonic() - t0
                        break
                except socket.timeout:
                    pass
                except OSError:
                    closed_at = time.monotonic() - t0
                    break
        finally:
            try:
                sock.close()
            except OSError:
                pass

        check("slow_body_closed", closed_at is not None,
              "20s 内服务端没关连接：正文读取不受绝对期限约束")
        if closed_at is not None:
            check("slow_body_closed_after_deadline", 8.5 <= closed_at <= 14.0,
                  "断开时刻=%.2fs（期望 10s 期限附近；过早=被别的判据拒了，过晚=期限没生效）"
                  % closed_at)

        # 主循环必须已释放：慢连接关掉后立刻还能服务状态查询
        st2, body2 = http_get(port, token, "/api/ping", timeout=5.0)
        check("ping_after", st2 == 200 and b'"ok":1' in body2,
              "status=%s（主循环仍被慢请求占着？）" % st2)
    finally:
        try:
            proc.terminate()
            proc.wait(timeout=5)
        except Exception:
            try:
                proc.kill()
            except Exception:
                pass

    print("REQ_DEADLINE %s" % ("PASS" if not fails else "FAIL"))
    return 0 if not fails else 1


if __name__ == "__main__":
    sys.exit(main())
