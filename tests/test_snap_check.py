#!/usr/bin/env python3
"""T7 判卷（冻结）：diff.json 必须恰为「新增 1 文件 10485760 字节、父链各级 delta=10485760、无消失、无其它变化」。
场景由 run_tests 构造：A 快照 → 向 g/00 加 extra10m.bin(10485760B) → B 快照。"""
import json
import sys

d = json.load(open(sys.argv[1], encoding="utf-8"))
CHECK = 10485760
checks = []
def check(name, ok, det=""):
    checks.append(ok)
    print(("PASS " if ok else "FAIL ") + name + (f" :: {det}" if not ok else ""))

check("added_only", len(d["added"]) == 1 and d["added"][0]["path"] == "g/00/extra10m.bin"
      and d["added"][0]["size"] == CHECK, str(d["added"]))
want_changed = {"", "g", "g/00"}
got = {c["path"]: c["delta"] for c in d["changed"]}
check("changed_only_root_chain", set(got) == want_changed, str(sorted(got)))
check("changed_delta_exact", all(v == CHECK for v in got.values()), str(got))
check("no_removed", len(d["removed"]) == 0, str(d["removed"]))
print("SNAP_CHECK %s" % ("PASS" if all(checks) else "FAIL"))
sys.exit(0 if all(checks) else 1)
