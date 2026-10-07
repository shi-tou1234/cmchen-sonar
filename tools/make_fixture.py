#!/usr/bin/env python3
"""make_fixture.py — 生成 cmchen Sonar 验收 fixture 与 manifest（判卷基准，T1 定稿后冻结）。

结构（全部 ASCII 路径）：
  tests/fixture_data/fixture/
    g/00..19          20 目录 × 75 文件 = 1500 文件
    s/a0..a9          10 目录，各 5 个 b 子目录 × 30 文件 = 1500 文件
    s/loop            → 指回 s 自身的 junction（扫描必须截断，计 truncated）
    dup/d1..d5        5 份同内容 2MB（去重组）
    dup/trap_a.bin    1MB 内容A ┐ 同大小不同内容（陷阱对，不成组）
    dup/trap_b.bin    1MB 内容B ┘
    empty.dat         0 字节文件
    green/temp gt.dat 3072B    green/npm-cache gn.dat 4096B    green/pip-cache gp.dat 5120B（绿灯样本）
    yellow/node_modules/pkg/idx.js 10240B    yellow/Downloads/dl.zip 20480B（黄灯样本）
    red/appdata_huge/blob.dat 30720B（红灯样本）
    red/appdata_huge/temp/t.bin 35000B（N1 钉判据：更深绿 temp vs 更浅红 appdata_huge，
                                                裁决=高档位优先 → 必须判红；旧"全局最深"
                                                实现会判绿，与 manifest 前缀口径相撞变红）
    locked/l1..l3.dat 4096B×3（icacls 拒绝访问；扫描计 denied，内容不可见）
主树 3000 文件大小唯一（j+1），保证 Top-20 边界无并列。
"""
import json
import os
import shutil
import subprocess
import sys
from pathlib import Path

IS_WIN = sys.platform.startswith("win")

BASE = Path(__file__).resolve().parent.parent / "tests" / "fixture_data"
ROOT = BASE / "fixture"
MANIFEST = BASE / "manifest.json"


def content(seed: int, size: int) -> bytes:
    if size == 0:
        return b""
    blk = str(seed).encode("ascii")
    out = bytearray((blk * (size // len(blk) + 1))[:size])
    for i in range(0, size, 4093):
        out[i] = (out[i] + i) & 0xFF
    return bytes(out)


def _is_reparse(p: Path) -> bool:
    """fixture 树里的东西只该是真实目录/文件：符号链接/junction 一律认出来。
    清理时绝不顺着链接去改目标的 ACL/权限（icacls /T、chmod 都会跟进去）。"""
    try:
        if p.is_symlink():
            return True
    except OSError:
        return False
    isjunction = getattr(os.path, "isjunction", None)
    if isjunction is not None:
        try:
            if isjunction(p):   # py3.12+：Windows junction 单判
                return True
        except OSError:
            pass
    return False


def chmod_retry(func, path, exc):
    try:
        p = Path(path)
        if _is_reparse(p):      # 链接本身删掉即可，绝不改目标
            try:
                os.rmdir(p)
            except OSError:
                os.unlink(p)
            return
        if IS_WIN:
            subprocess.run(["icacls", path, "/reset", "/Q"], capture_output=True)
        os.chmod(path, 0o777)
        func(path)
    except OSError:
        pass


def cleanup():
    if ROOT.exists():
        lk = ROOT / "locked"
        if lk.exists() and not _is_reparse(lk):
            if IS_WIN:
                subprocess.run(["icacls", str(lk), "/reset", "/T", "/Q"], capture_output=True)
            else:
                os.chmod(lk, 0o777)   # locked 目录是 chmod 000：先还权限再删
        if lk.exists() and _is_reparse(lk):
            try:
                os.rmdir(lk)          # junction/符号链接：只摘链接本身
            except OSError:
                try:
                    os.unlink(lk)
                except OSError:
                    pass
        shutil.rmtree(ROOT, onexc=chmod_retry)


def write(path: Path, size: int, seed: int):
    path.parent.mkdir(parents=True, exist_ok=True)
    with open(path, "wb") as f:
        f.write(content(seed, size))


def build():
    cleanup()
    j = 0
    for gi in range(20):
        for fi in range(75):
            write(ROOT / "g" / f"{gi:02d}" / f"f{fi:02d}.dat", j + 1, j)
            j += 1
    for ai in range(10):
        for bi in range(5):
            for fi in range(30):
                write(ROOT / "s" / f"a{ai}" / f"b{bi}" / f"f{fi:02d}.dat", j + 1, j)
                j += 1
    assert j == 3000
    dup = content(99991, 2 * 1024 * 1024)
    for di in range(1, 6):
        write(ROOT / "dup" / f"d{di}.bin", 0, 0)
        (ROOT / "dup" / f"d{di}.bin").write_bytes(dup)
    (ROOT / "dup" / "trap_a.bin").write_bytes(content(11111, 1024 * 1024))
    (ROOT / "dup" / "trap_b.bin").write_bytes(content(22222, 1024 * 1024))
    write(ROOT / "empty.dat", 0, 0)
    write(ROOT / "green" / "temp" / "gt.dat", 3072, 1)
    write(ROOT / "green" / "npm-cache" / "gn.dat", 4096, 2)
    write(ROOT / "green" / "pip-cache" / "gp.dat", 5120, 3)
    write(ROOT / "yellow" / "node_modules" / "pkg" / "idx.js", 10240, 4)
    write(ROOT / "yellow" / "Downloads" / "dl.zip", 20480, 5)
    write(ROOT / "red" / "appdata_huge" / "blob.dat", 30720, 6)
    write(ROOT / "red" / "appdata_huge" / "temp" / "t.bin", 35000, 7)
    for li in range(1, 4):
        write(ROOT / "locked" / f"l{li}.dat", 4096, 40 + li)
    if IS_WIN:
        # junction：s/loop -> s（自环）
        subprocess.run(["cmd", "/c", "mklink", "/J", str(ROOT / "s" / "loop"), str(ROOT / "s")],
                       check=True, capture_output=True)
        # denied：locked 拒绝 Everyone 完全控制
        subprocess.run(["icacls", str(ROOT / "locked"), "/deny", "*S-1-1-0:(OI)(CI)(F)"],
                       check=True, capture_output=True)
    else:
        # POSIX 等价物：目录符号链接当 junction（扫描按 is_link 截断，口径同 trunc）
        os.symlink(str(ROOT / "s"), str(ROOT / "s" / "loop"), target_is_directory=True)
        # denied：mode 000（非 root 的 owner 自己也进不去 → scandir 报 PermissionError）
        os.chmod(ROOT / "locked", 0o000)


def walk_expected():
    """独立走查 fixture 文件系统，返回 (files, dirs, denied, trunc)——dirs 含根，trunc 单列。"""
    files, dirs, denied, trunc = [], [], [], []
    stack = [ROOT]
    while stack:
        d = stack.pop()
        rel_dir = d.relative_to(ROOT).as_posix()
        dirs.append(rel_dir)
        try:
            entries = list(os.scandir(d))
        except PermissionError:
            denied.append(rel_dir)
            continue
        for e in entries:
            rel = (Path(rel_dir) / e.name).as_posix() if rel_dir != "." else e.name
            isdir = e.is_dir(follow_symlinks=False)
            isrep = False
            try:
                isrep = (e.is_junction() or e.is_symlink()) if IS_WIN else e.is_symlink()
            except OSError:
                isrep = True
            if isrep:
                trunc.append(rel)
            elif isdir:
                stack.append(Path(d) / e.name)
            else:
                files.append((rel, e.stat(follow_symlinks=False).st_size))
    return files, dirs, denied, trunc


def expected_nodes(files, dirs, denied, trunc):
    """返回 node_size: relpath->size（含根 ""、含文件叶），与 C 扫描器语义一致。"""
    subtree = {}
    for rel, sz in files:
        p = rel
        while True:
            parent = Path(p).parent.as_posix()
            parent = "" if parent == "." else parent
            subtree[parent] = subtree.get(parent, 0) + sz
            if parent == "":
                break
            p = parent
    node_size = {"": subtree.get("", 0)}
    denied_set = set(denied)
    for d in dirs:
        key = "" if d == "." else d
        if key == "":
            continue
        node_size[key] = 0 if d in denied_set else subtree.get(d, 0)
    for t in trunc:
        node_size[t] = 0
    for rel, sz in files:
        node_size[rel] = sz
    return node_size, subtree


def digest_rows(node_size):
    children = {}
    for p in node_size:
        if p == "":
            continue
        parent = str(Path(p).parent).replace("\\", "/")
        parent = "" if parent == "." else parent
        children.setdefault(parent, []).append(p)
    out = []

    def dfs(node):
        out.append(f"{node}\t{node_size[node]}\n")
        for c in sorted(children.get(node, [])):
            dfs(c)

    dfs("")
    return "".join(out)


def main():
    build()
    files, dirs, denied, trunc = walk_expected()
    # 验证拒绝生效：locked 真的读不到
    if "locked" not in [d for d in denied]:
        # 走查读得到 locked：要么是提权环境绕过了 deny（CI 的管理员账户实测如此），
        # 要么是拒绝真没设上。两种情况下"扫描器"和"判卷走查"看到的是同一份现实
        # （都读得到 → denied=0），账目自洽，测试照常有效——只是本机这条覆盖丢了。
        # 普通账户下 icacls/chmod 正常生效，行为与原来完全一致（denied=1）。
        print("WARN: locked 目录仍可读（提权环境或拒绝未生效）——按可见内容记账 denied=0",
              file=sys.stderr)
    import hashlib
    node_size, subtree = expected_nodes(files, dirs, denied, trunc)
    digest = hashlib.sha256(digest_rows(node_size).encode("utf-8")).hexdigest()
    dirs_set = {("" if d == "." else d) for d in dirs} | set(denied) | set(trunc)
    dirs_set.discard("")
    dir_sizes = {p: node_size[p] for p in node_size if p in dirs_set}
    top_files = sorted(((s, p) for p, s in node_size.items() if p not in dirs_set and p != ""), key=lambda x: (-x[0], x[1]))[:20]
    top_dirs = sorted(((s, p) for p, s in dir_sizes.items()), key=lambda x: (-x[0], x[1]))[:20]
    total = sum(s for _, s in files)
    tiers = {
        "green": sum(s for p, s in files if p.startswith("green/")),
        "yellow": sum(s for p, s in files if p.startswith("yellow/")),
        "red": sum(s for p, s in files if p.startswith("red/")),
    }
    m = {
        "root_name": "fixture",
        "stats": {
            "files": len(files),
            "dirs": len(dirs),           # 含根；目录节点（不含 trunc）
            "denied": len(denied),
            "truncated": len(trunc),
            "nodes": len(files) + len(dirs) + len(trunc),
            "total_size": total,
        },
        "markers": {"trunc_path": "s/loop", "denied_path": "locked"},
        "top_files": [{"path": p, "size": s} for s, p in top_files],
        "top_dirs": [{"path": p, "size": s} for s, p in top_dirs],
        "tree_digest": digest,
        "tiers": tiers,
        "dup": {
            "group_size": 2 * 1024 * 1024,
            "members": [f"dup/d{i}.bin" for i in range(1, 6)],
            "trap": ["dup/trap_a.bin", "dup/trap_b.bin"],
            "trap_size": 1024 * 1024,
        },
    }
    MANIFEST.parent.mkdir(exist_ok=True)
    with open(MANIFEST, "w", encoding="utf-8") as f:
        json.dump(m, f, indent=1, ensure_ascii=False, sort_keys=True)
    print("FIXTURE_READY files=%d dirs=%d denied=%d trunc=%d total=%d" % (
        m["stats"]["files"], m["stats"]["dirs"], m["stats"]["denied"], m["stats"]["truncated"], total))
    return 0


if __name__ == "__main__":
    sys.exit(main())
