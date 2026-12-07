#!/usr/bin/env python3
"""doc_sync_check.py —— 文档易变数字对账（可失败断言）。

为什么有它（2026-10-05 外部严苛评审 + 文档专项建议）：这个项目已经为"版本的三个来源"
建了 version_sync 断言，但文档里的其它易变数字（提交数、关键帧数、帧预算、断言数）
全靠人手改——历史上就烂过（README 写 24 个关键帧实际 23、98 vs 100 次提交、
"每帧 ≤5ms" 与代码 40ms 打架、答辩提纲自述字数虚报）。这里把同一招落到实处：
**对得上就绿，对不上就红**，改文档时跑一遍即可，不靠记忆。

检查项：
  ① 提交数（git rev-list --count HEAD）== 文档"当前口径"的各处声明；
  ② 关键帧数（grep -c '@keyframes' web/style.css）== README/术语表/报告/style-notes 的声明；
  ③ 帧预算口径：全部交付文档不许再出现 "≤5ms"（代码是 40ms）；
  ④ 断言数：README/答辩提纲/术语表/报告四处"当前口径"互相一致（不与运行值比——
     各平台跑出来的加权条目数本来不同，运行值以 run_tests 末行的双口径输出为准）。

用法：python tools/doc_sync_check.py   （从仓库根跑；run_tests.sh 的 T13 调它）
"""
import io
import re
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
fails = []


def read(rel):
    return io.open(ROOT / rel, encoding="utf-8").read()


def check(name, ok, detail=""):
    print(("PASS " if ok else "FAIL ") + name + ((" :: " + detail) if not ok else ""))
    if not ok:
        fails.append(name)


# ① 已记录的开发快照提交数
n_commit = subprocess.run(
    ["git", "rev-list", "--count", "3b0ed6f"], cwd=ROOT,
    capture_output=True, text=True).stdout.strip()
readme = read("README.md")
tigang = read("docs/答辩提纲.md")
report = read("docs/课程设计报告.md")
gloss = read("docs/术语与名词对照表.md")

commit_claims = []
commit_claims += [("报告 导语", report, r"截至 2026-10-07 的 (\d+) 次提交")]
commit_claims += [("报告 7.1", report, r"项目共有 \*\*(\d+) 次提交\*\*")]
commit_claims += [("报告 9.2", report, r"\d+ 个提交日、(\d+) 次历史提交")]
commit_claims += [("报告 素材", report, r"(\d+) 次提交记录")]
commit_claims += [("提纲 关键数字", tigang, r"截至 2026-10-07 的历史快照包含 \d+ 个提交日、(\d+) 次提交")]
for name, text, pat in commit_claims:
    m = re.search(pat, text)
    check("commit_count:" + name, bool(m) and m.group(1) == n_commit,
          "文档=%s git=%s" % (m.group(1) if m else None, n_commit))

# ② 关键帧数（数 style.css 里真实的 @keyframes）
kf = len(re.findall(r"@keyframes\s+[A-Za-z0-9_-]+", read("web/style.css")))
sync = read("web/style-notes.md")
check("keyframes:README", ("%d 个关键帧" % kf) in readme, "style.css=%d" % kf)
check("keyframes:术语表", ("本项目共 %d 条" % kf) in gloss, "style.css=%d" % kf)
check("keyframes:报告", ("%d 个关键帧分五组" % kf) in report, "style.css=%d" % kf)
check("keyframes:style-notes", ("%d 个 `@keyframes`" % kf) in sync, "style.css=%d" % kf)
# 分类表逐行与 style.css 实际一致（每个名字真在 css 里、起始行对得上）
css = read("web/style.css")
kf_lines = {m.group(1): css[:m.start()].count("\n") + 1
            for m in re.finditer(r"@keyframes\s+([A-Za-z0-9_-]+)", css)}
rows = re.findall(r"\| \d+ \| `([A-Za-z0-9_-]+)` \| (\d+) \|", sync)
named = set(kf_lines)
missing = [n for n, _ in rows if n not in named]
drift = ["%s(表=%s 实际=%s)" % (n, ln, kf_lines.get(n)) for n, ln in rows
         if n in kf_lines and str(kf_lines[n]) != ln]
check("keyframes:分类表完整", not missing and not drift,
      "缺失=%s 行号漂移=%s" % (missing, drift))
check("keyframes:分类表条数", len(rows) == kf, "表=%d css=%d" % (len(rows), kf))

# ③ 帧预算口径：交付文档不许再有 ≤5ms / 每帧 5ms / "跑 5 毫秒"等旧口径变体；README 必须写对 40ms
bad5 = [f for f, t in (("README.md", readme), ("docs/答辩提纲.md", tigang),
                       ("docs/课程设计报告.md", report), ("docs/术语与名词对照表.md", gloss))
        if "≤5ms" in t or "每帧 5ms" in t or "跑 5 毫秒" in t or "5 毫秒就停" in t]
check("frame_budget:无残留5ms", not bad5, "仍含 ≤5ms 的文档：%s" % bad5)
check("frame_budget:README=40ms", "每帧 40ms" in readme)

# ④ 断言数四处"当前口径"互相一致
def grab(text, pat):
    m = re.search(pat, text)
    return m.group(1) if m else None

claims = {
    "README": grab(readme, r"全工程 \*\*(\d+) 条自动化断言\*\*"),
    "提纲": grab(tigang, r"\*\*(\d+) 条自动化断言\*\*"),
    "术语表": grab(gloss, r"本项目共 (\d+) 条（Windows 本机口径"),
    "报告": grab(report, r"\*\*v2\.4\.2 发布验收为 (\d+) 条\*\*"),
}
vals = set(claims.values())
check("assertions:四处一致", len(vals) == 1 and None not in vals, str(claims))

# ⑤ 模块行数表（报告 §3.2）逐行对账：表里写多少行，磁盘上就得是多少行——
#    这张表历史上烂过（dedup.c 写 570 实际 1237、scan.c 写 665 实际 627）。
def _lines(rel):
    with io.open(ROOT / rel, encoding="utf-8", errors="replace") as f:
        return sum(1 for _ in f)

rows = 0
mismatch = []
for line in report.splitlines():
    m = re.match(r"^\|\s*[^|]+\|\s*([^|]+)\|\s*([\d\s+/]+)\|", line)
    if not m:
        continue
    files_cell, nums_cell = m.group(1), m.group(2)
    files = re.findall(r"`([^`]+)`", files_cell)
    nums = re.findall(r"\d+", nums_cell)
    if not files or len(files) != len(nums):
        continue                       # 复杂行（如"已裁撤"）跳过
    rows += 1
    fdir = files[0].rsplit("/", 1)[0] if "/" in files[0] else ""
    for fname, num in zip(files, nums):
        if "/" not in fname and fdir:
            fname = fdir + "/" + fname   # 表里"`src/xplat.h` + `xplat_win.c`"这类只写一次目录
        fp = ROOT / fname
        if not fp.is_file():
            mismatch.append(fname + "(文件不存在)")
            continue
        real = _lines(fname)
        if real != int(num):
            mismatch.append("%s 表=%s 实际=%d" % (fname, num, real))
# ⑤b 精读卷"文件（N 行）"声明对账（2026-10-07 复核轮新增）
import glob as _g2
_mismatch2 = []
for _f in _g2.glob(str(ROOT / "docs" / "精读" / "*.md")):
    for _m in re.finditer(r"`([\w\-./]+\.[A-Za-z]{1,5})`（现?(\d+) 行[，)）]", io.open(_f, encoding="utf-8").read()):
        _p = ROOT / _m.group(1)
        if _p.is_file():
            _real = _lines(str(_p.relative_to(ROOT)).replace("\\", "/"))
            if _real != int(_m.group(2)):
                # 注意 _f 是 glob 给的字符串：这里以前写 _f.name，一旦真的对不上就先崩在
                # 报错语句上（检查器最该能说话的时候反而失语）。Path 化再取名即可。
                _mismatch2.append("%s %s 表=%s 实=%d" % (Path(_f).name, _m.group(1), _m.group(2), _real))
check("jreading:行数声明", not _mismatch2, "; ".join(_mismatch2[:6]))

# ⑦ 正文文本卫生：** 奇偶（排除反引号跨点）、空引用、伪小节号
_bad_hygiene = []
for _f in sorted(_g2.glob(str(ROOT / "docs" / "精读" / "*.md"))) + [str(ROOT / "README.md"), str(ROOT / "docs" / "课程设计报告.md")]:
    _inf = False
    for _i, _l in enumerate(io.open(_f, encoding="utf-8").read().split("\n"), 1):
        if _l.startswith("```"): _inf = not _inf; continue
        if _inf: continue
        _vis = re.sub(r"`[^`]*`", "", _l)
        if _vis.count("**") % 2 == 1: _bad_hygiene.append("%s:%d **奇偶" % (_f.name, _i))
        if "（见 ）" in _l or "理由写在 ：" in _l or "落在 ）" in _l: _bad_hygiene.append("%s:%d 空引用" % (_f.name, _i))
        if re.search(r"见 §\d{3,}", _l): _bad_hygiene.append("%s:%d 伪小节" % (_f.name, _i))
check("hygiene:破句与空引用", not _bad_hygiene, "; ".join(_bad_hygiene[:8]))

check("module_table:行数逐行", rows >= 20 and not mismatch,
      "对账行数=%d 不一致=%s" % (rows, mismatch))

# ⑥ 总量口径三连（报告/提纲的"约 X 万行 / Yk 行"）
import glob as _glob
hand = 0
for f in _glob.glob(str(ROOT / "src" / "*.c")) + _glob.glob(str(ROOT / "src" / "*.h"))         + _glob.glob(str(ROOT / "src" / "*.m")):
    if "webassets.c" in f.replace("\\", "/"):
        continue
    hand += _lines(str(Path(f).relative_to(ROOT)).replace("\\", "/"))
assets = _lines("src/webassets.c")
front = sum(_lines("web/" + n) for n in
            ("app.js", "ui.js", "scan.js", "panels.js", "panel_tm.js", "algo_scenes.js", "algo_demo.js",
             "actions.js", "pure.js", "style.css", "index.html"))
m1 = re.search(r"手写 C 约 ([\d.]+) 万行", report)
m2 = re.search(r"密文资源 \)?([\d.]+)k 行|([\d.]+)k 行是构建生成的密文资源", report)
m3 = re.search(r"前端 ([\d.]+)k 行", report)
check("totals:手写C", m1 and abs(float(m1.group(1)) - round(hand / 1000, 0) / 10) < 0.06,
      "报告=%s 实测=%d" % (m1.group(1) if m1 else None, hand))
km = re.search(r"([\d.]+)k 行是构建生成的密文资源", report)
check("totals:密文资源", km and abs(float(km.group(1)) - round(assets / 100, 0) / 10) < 0.06,
      "报告=%s 实测=%d" % (km.group(1) if km else None, assets))
check("totals:前端", m3 and abs(float(m3.group(1)) - round(front / 100, 0) / 10) < 0.06,
      "报告=%s 实测=%d" % (m3.group(1) if m3 else None, front))

print("DOC_SYNC %s" % ("PASS" if not fails else "FAIL"))
sys.exit(0 if not fails else 1)
