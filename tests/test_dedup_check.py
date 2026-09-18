#!/usr/bin/env python3
"""T4 判卷（冻结）：dup 报告必须恰好 1 组=manifest 的 5 成员，陷阱对绝不成组、绝无其他组。"""
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
man = json.load(open(HERE / "fixture_data" / "manifest.json", encoding="utf-8"))
rep = json.load(open(sys.argv[1], encoding="utf-8"))

checks = []
def check(name, ok, det=""):
    checks.append(ok)
    print(("PASS " if ok else "FAIL ") + name + (f" :: {det}" if not ok else ""))

gs = rep["groups"]
check("exactly_one_group", len(gs) == 1, f"groups={len(gs)}: {gs}")
if len(gs) == 1:
    check("group_size", gs[0]["size"] == man["dup"]["group_size"], f'{gs[0]["size"]}')
    check("group_members", gs[0]["members"] == sorted(man["dup"]["members"]), str(gs[0]["members"]))
flat = [m for g in gs for m in g["members"]]
check("traps_not_grouped", not any(t in flat for t in man["dup"]["trap"]), str(flat))
print("DUP_CHECK %s" % ("PASS" if all(checks) and len(checks) >= 4 else "FAIL"))
sys.exit(0 if all(checks) and len(checks) >= 4 else 1)
