#!/usr/bin/env python3
# -*- coding: utf-8 -*-
r"""--plan 三模式判卷（任务 1）。
用法: python tests/test_plan_check.py <dsight_cli.exe>
5 项断言：full=固定盘全集、quick=C:\+排除 Windows（大小写不敏感）、
custom 原样回显（含中文/正斜杠）、custom 缺 --root 报错、坏 mode 报错。
全过打印 PLAN_CHECK_PASS 5 并 exit 0；任何一项失败 exit 1。"""
import ctypes
import json
import subprocess
import sys


def fixed_drives():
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

    # 1. full：roots 与系统真实固定盘集合完全一致，且 ≥1、形如 X:\
    r = run_plan(exe, "full")
    assert r.returncode == 0, r.stdout + r.stderr
    plan = json.loads(r.stdout.decode("utf-8"))
    real = fixed_drives()
    assert plan["roots"] == real, f"full roots {plan['roots']} != fixed {real}"
    assert len(plan["roots"]) >= 1
    for x in plan["roots"]:
        assert len(x) == 3 and x[1] == ":" and x[2] == "\\", x
    n += 1
    print(f"PASS plan_full_roots {plan['roots']}")

    # 2. quick：roots == [C:\]，excluded 大小写不敏感地包含 C:\Windows\
    r = run_plan(exe, "quick")
    assert r.returncode == 0
    plan = json.loads(r.stdout.decode("utf-8"))
    assert plan["roots"] == ["C:\\"], plan["roots"]
    norm = [e.lower().replace("/", "\\") for e in plan["excluded"]]
    assert "c:\\windows\\" in norm, norm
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
