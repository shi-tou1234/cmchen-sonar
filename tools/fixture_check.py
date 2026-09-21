#!/usr/bin/env python3
"""fixture_check.py — DiskSight T1 判卷（冻结）：比对 dsight --dump-json 与 manifest。
用法: python tools/fixture_check.py <dump.json>
每项检查输出 PASS/FAIL 行；任一 FAIL 退出码 1。"""
import hashlib
import json
import sys
from pathlib import Path

HERE = Path(__file__).resolve().parent
MANIFEST = HERE.parent / "tests" / "fixture_data" / "manifest.json"

checks = []


def check(name, ok, detail=""):
    checks.append(ok)
    print(("PASS " if ok else "FAIL ") + name + (f" :: {detail}" if detail and not ok else ""))


def walk_tree(node, prefix, out):
    rel = prefix
    out[rel] = node
    for c in node.get("children", []):
        child_rel = f"{rel}/{c['name']}" if rel else c["name"]
        walk_tree(c, child_rel, out)


def digest_from_dump(dump):
    nodes = {}
    root = dump["root"]
    # 根名不计入 relpath：从根直接开始
    def rec(n, prefix):
        rel = prefix
        nodes[rel] = n["size"]
        for c in n.get("children", []):
            child = f"{rel}/{c['name']}" if rel else c["name"]
            rec(c, child)
    rec(root, "")
    children = {}
    for p in nodes:
        if p == "":
            continue
        parent = str(Path(p).parent).replace("\\", "/")
        parent = "" if parent == "." else parent
        children.setdefault(parent, []).append(p)
    lines = []
    def dfs(k):
        lines.append(f"{k}\t{nodes[k]}\n")
        for c in sorted(children.get(k, [])):
            dfs(c)
    dfs("")
    return hashlib.sha256("".join(lines).encode("utf-8")).hexdigest()


def main():
    dump_path = Path(sys.argv[1])
    dump = json.load(open(dump_path, encoding="utf-8"))
    man = json.load(open(MANIFEST, encoding="utf-8"))
    ms, ds = man["stats"], dump["stats"]

    check("stats.files", ms["files"] == ds["files"], f"{ms['files']} vs {ds['files']}")
    check("stats.dirs", ms["dirs"] == ds["dirs"], f"{ms['dirs']} vs {ds['dirs']}")
    check("stats.denied", ms["denied"] == ds["denied"], f"{ms['denied']} vs {ds['denied']}")
    check("stats.truncated", ms["truncated"] == ds["truncated"], f"{ms['truncated']} vs {ds['truncated']}")
    check("stats.nodes", ms["nodes"] == ds["nodes"], f"{ms['nodes']} vs {ds['nodes']}")
    check("stats.total_size", ms["total_size"] == ds["total_size"], f"{ms['total_size']} vs {ds['total_size']}")
    check("root.size==total", dump["root"]["size"] == ds["total_size"],
          f"{dump['root']['size']} vs {ds['total_size']}")
    check("tree_digest", man["tree_digest"] == dump.get("tree_digest"),
          f"{man['tree_digest'][:12]}… vs {dump.get('tree_digest','')[:12]}…")
    # 独立重算：从 dump 树自己算一遍摘要（双实现一致性）
    check("digest_self", digest_from_dump(dump) == dump.get("tree_digest"), "dump 树重算 ≠ dump 声明")

    # 标记位置
    nodes = {}
    walk_tree(dump["root"], "", nodes)
    tp, dp = man["markers"]["trunc_path"], man["markers"]["denied_path"]
    check("marker.trunc", tp in nodes and nodes[tp].get("trunc") == 1, f"{tp} 未标 trunc")
    check("marker.denied", dp in nodes and nodes[dp].get("denied") == 1, f"{dp} 未标 denied")
    check("marker.denied_empty", dp in nodes and len(nodes[dp].get("children", [])) == 0,
          "denied 目录不应有 children")

    # Top 列表逐位一致
    mf, df = man["top_files"], dump["top_files"]
    check("top_files", mf == df, f"期望 {mf[:2]}… 实得 {df[:2]}…")
    md, dd = man["top_dirs"], dump["top_dirs"]
    check("top_dirs", md == dd, f"期望 {md[:2]}… 实得 {dd[:2]}…")

    # 全文件与真实文件系统大小抽查（第三个信息源：文件系统本身）
    fdir = HERE.parent / "tests" / "fixture_data" / "fixture"
    bad = 0
    checked = 0
    for rel, n in nodes.items():
        if not rel or n.get("dir") or n.get("trunc"):
            continue  # 只比真实文件；目录/junction/符号链接的 stat 大小无口径意义
            # （trunc 必须排除：p.stat() 会跟随符号链接——Windows junction 跟随后
            #  目录 st_size=0 恰好与 dump 的 0 对上，POSIX symlink 跟随后是目录的
            #  inode 大小，与链接自身的 1 字节对不上。这不是扫描器的错，是判卷口径错。）
        p = fdir / rel
        try:
            real = p.stat().st_size
            checked += 1
            if real != n["size"]:
                bad += 1
                if bad < 4:
                    print(f"  size mismatch {rel}: fs={real} dump={n['size']}")
        except OSError:
            pass
    check("fs_sizes_all", bad == 0, f"{bad}/{checked} 不一致")

    npass = sum(checks)
    print("FIXTURE_CHECK %s checks=%d/%d" % ("PASS" if npass == len(checks) else "FAIL", npass, len(checks)))
    return 0 if npass == len(checks) else 1


if __name__ == "__main__":
    sys.exit(main())
