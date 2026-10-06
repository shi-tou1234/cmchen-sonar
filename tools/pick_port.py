#!/usr/bin/env python3
"""pick_port.py BASE —— 从 BASE 起找一个 127.0.0.1 上没被监听的端口并打印。

为什么需要它（2026-10-05 审查补）：accept_ui/accept_dup/accept_green 各自钉死一个
CDP 端口（9333/9335/9336）。上一轮留下的僵尸浏览器（CI 上杀不干净、本机调试残留）
会占着端口，新起的 headless 浏览器要么绑定失败、要么 CDP 连到**上一轮**的实例——
症状是"页面全对、唯独真点击段握手全程超时"，极难排查。改成每次现找一个空闲端口，
这类 flake 从源头消失。找不到（连查 64 个都占用）退出码 1，脚本据此报错。
"""
import socket
import sys

base = int(sys.argv[1]) if len(sys.argv) > 1 else 9333
for p in range(base, base + 64):
    s = socket.socket()
    try:
        s.bind(("127.0.0.1", p))
    except OSError:
        continue
    else:
        print(p)
        sys.exit(0)
    finally:
        s.close()
sys.exit(1)
