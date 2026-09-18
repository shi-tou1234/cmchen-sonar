#!/usr/bin/env python3
"""T5 判卷（冻结）：三档字节对号入座 + 守恒（g+y+r+other==total）。"""
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
man = json.load(open(HERE / "fixture_data" / "manifest.json", encoding="utf-8"))
t = json.load(open(sys.argv[1], encoding="utf-8"))
checks = []
def check(name, ok, det=""):
    checks.append(ok)
    print(("PASS " if ok else "FAIL ") + name + (f" :: {det}" if not ok else ""))

check("green", t["green"] == man["tiers"]["green"], f'{t["green"]} vs {man["tiers"]["green"]}')
check("yellow", t["yellow"] == man["tiers"]["yellow"], f'{t["yellow"]} vs {man["tiers"]["yellow"]}')
check("red", t["red"] == man["tiers"]["red"], f'{t["red"]} vs {man["tiers"]["red"]}')
check("conservation", t["green"] + t["yellow"] + t["red"] + t["other"] == t["total"],
      f'g+y+r+o={t["green"]+t["yellow"]+t["red"]+t["other"]} total={t["total"]}')
check("other_nonneg", t["other"] >= 0)
print("TIERS_CHECK %s" % ("PASS" if all(checks) else "FAIL"))
sys.exit(0 if all(checks) else 1)
