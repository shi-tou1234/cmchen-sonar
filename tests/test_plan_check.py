#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""--plan 三模式判卷（任务 1）。
用法: python tests/test_plan_check.py <dsight_cli[.exe]>
5 项断言：full=固定卷全集（Windows 与真实盘集合逐一相等；POSIX 逐根是存在的绝对路径）、
quick 根+系统排除（win=C:\ + C:\Windows\；posix=/ + /proc(/System) + 家目录回收站）、
custom 原样回显（含中文/正斜杠）、custom 缺 --root 报错、坏 mode 报错。
全过打印 PLAN_CHECK_PASS 5 并 exit 0；任何一项失败 exit 1。"""
import json
import os
import subprocess
import sys

IS_WIN = sys.platform.startswith("win")


def fixed_drives():
    """Windows：ctypes 枚举真实固定盘（与 plan.c 同口径 DRIVE_FIXED）。"""
    import ctypes
    k32 = ctypes.windll.kernel32
    mask = k32.GetLogicalDrives()
    out = []
    for i in range(26):
        if (mask >> i) & 1:
            d = f"{chr(65 + i)}:\\"
            if k32.GetDriveTypeW(ctypes.c_wchar_p(d)) == 3:  # DRIVE_FIXED
                out.append(d)
    return out


def run_plan(exe, mode, root=None):
    cmd = [exe, "--plan", mode]
    if root is not None:
        cmd += ["--root", root]
    r = subprocess.run(cmd, capture_output=True, timeout=30)
    return r


def main():
    exe = sys.argv[1]
    n = 0

    # 1. full：Windows=与真实固定盘集合完全一致；POSIX=每根都是存在的绝对路径
    r = run_plan(exe, "full")
    assert r.returncode == 0, r.stdout + r.stderr
    plan = json.loads(r.stdout.decode("utf-8"))
    assert len(plan["roots"]) >= 1, plan["roots"]
    if IS_WIN:
        real = fixed_drives()
        assert plan["roots"] == real, f"full roots {plan['roots']} != fixed {real}"
        for x in plan["roots"]:
            assert len(x) == 3 and x[1] == ":" and x[2] == "\\", x
    else:
        for x in plan["roots"]:
            assert x.startswith("/") and os.path.isdir(x.rstrip("/") or "/"), x
    n += 1
    print(f"PASS plan_full_roots {plan['roots']}")

    # 2. quick：Windows= C:\ + 排除 C:\Windows\；POSIX= / + /proc(/System) + 家目录回收站
    r = run_plan(exe, "quick")
    assert r.returncode == 0
    plan = json.loads(r.stdout.decode("utf-8"))
    if IS_WIN:
        assert plan["roots"] == ["C:\\"], plan["roots"]
        norm = [e.lower().replace("/", "\\") for e in plan["excluded"]]
        assert "c:\\windows\\" in norm, norm
    else:
        assert plan["roots"] == ["/"], plan["roots"]
        mark = "/System" if sys.platform == "darwin" else "/proc"
        ex = [e.lower().rstrip("/") for e in plan["excluded"]]
        assert mark.lower() in ex, (mark.lower(), plan["excluded"])
        home = os.environ.get("HOME", "").lower().rstrip("/")
        if home and home != "/":
            assert any(e.startswith(home + "/.trash") or
                       e.startswith(home + "/.local/share/trash") for e in ex), plan["excluded"]
    n += 1
    print(f"PASS plan_quick {plan['roots']} excl={plan['excluded']}")

    # 3. custom：传入路径原样回显（中文 + 正斜杠，验证 argv UTF-8 链路）
    p = "D:/项目/作业/__计划_回显__测试"
    r = run_plan(exe, "custom", p)
    assert r.returncode == 0
    plan = json.loads(r.stdout.decode("utf-8"))
    assert plan["roots"] == [p], plan["roots"]
    n += 1
    print(f"PASS plan_custom_echo {plan['roots']}")

    # 4. custom 缺 --root → 非 0 退出
    r = run_plan(exe, "custom")
    assert r.returncode != 0
    n += 1
    print("PASS plan_custom_missing_root_rejected")

    # 5. 坏 mode → 非 0 退出
    r = run_plan(exe, "nope")
    assert r.returncode != 0
    n += 1
    print("PASS plan_bad_mode_rejected")

    print(f"PLAN_CHECK_PASS {n}")
    return 0


if __name__ == "__main__":
    sys.exit(main())
