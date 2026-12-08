#!/usr/bin/env bash
# cmchen Sonar 总验收（网页版重构后定稿）：一条命令跑全套，末行 ALL PASS / SOMETHING FAILED。
# 判定只依赖：forge.bat、tests/、tools/ 冻结脚本 + 文件系统。任何 SKIP 不允许出现。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出：CI 的 Windows 控制台默认 cp1252，print 一遇中文直接抛异常，
# 会把"逻辑其实已经通过"的断言炸成 FAIL（首轮 CI 十几个红灯全是这么来的）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
# 平台探测（本脚本永远跑在 Git Bash / POSIX shell 下）：
#   IS_WIN=1 → Windows 套件（forge 构建、.exe、PE 断言、应用窗口真点）；
#   否则     → POSIX 套件（make 构建、无 .exe 后缀；macOS/Linux 共用）。
case "$(uname -s 2>/dev/null)" in MINGW*|MSYS*|CYGWIN*) IS_WIN=1 ;; *) IS_WIN= ;; esac
PY=$(command -v python3 >/dev/null 2>&1 && echo python3 || echo python)
if [ -n "$IS_WIN" ]; then EXE=./build/cmchen-sonar.exe; else EXE=./build/cmchen-sonar; fi
PASS=0; FAIL=0; CHECKS=0
ok()  { PASS=$((PASS+1)); CHECKS=$((CHECKS+${2:-1})); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }
say() { echo "--- $1"; }

# ---------- 并发锁：同一时刻只许一轮验收在跑 ----------
# 两轮并发会互相破坏：三件事全是同工程同机器——① fixture 被对方重建（make_fixture
# 会清掉对方正扫的目录）；② 单实例互斥让窗口探针摸到对方的窗口；③ 残留判据被
# 对方进程攥着的自管目录句柄污染。2026-10-02 的 CI 假红与本地两轮连跑的失败项，
# 全是这一类"幽灵红"。mkdir 是原子的，天然互斥原语：
#   拿不到锁 → 看锁里记的 PID 是不是还活着（kill -0，并发的双方都是 bash，
#   MSYS 进程表看得见）且锁龄 < 30 分钟；两条都满足就是真有人在跑，劝退；
#   否则视为残锁（硬杀/断电留下），清掉重拿。正常退出与失败退出都经 trap 收锁。
mkdir -p build
SUITE_LOCK=build/.suite.lock
if ! mkdir "$SUITE_LOCK" 2>/dev/null; then
    lock_pid=""; lock_ts=""
    read -r lock_pid lock_ts < "$SUITE_LOCK/pid" 2>/dev/null || true
    now=$(date +%s)
    age=$((now - ${lock_ts:-$now}))
    if [ -n "$lock_pid" ] && kill -0 "$lock_pid" 2>/dev/null && [ "$age" -lt 1800 ]; then
        echo "LOCKED: 另一轮验收正在跑（PID $lock_pid，已持锁 $age 秒）。"
        echo "        并发跑会互相吃 fixture、撞单实例、污染残留判据——等它结束再来。"
        exit 1
    fi
    echo "残锁清理解除（持锁进程已不在，或锁龄 ${age}s 超限），重新拿锁"
    rm -rf "$SUITE_LOCK"
    mkdir "$SUITE_LOCK" 2>/dev/null || { echo "LOCKED: 残锁清不掉，手工删 build/.suite.lock 后重试"; exit 1; }
fi
echo "$$ $(date +%s)" > "$SUITE_LOCK/pid"
trap 'rm -rf "$SUITE_LOCK"' EXIT

say "build"
if [ -n "$IS_WIN" ]; then
  if cmd //c forge.bat cli 2>&1 | grep -q BUILD_OK; then ok build_cli; else bad build_cli; fi
else
  # 单份事实源是 Makefile（forge.bat 只是 Windows 壳）；输出进日志，失败才摊开。
  # mkdir 必须在重定向之前：shell 先创建输出文件，此时 build/ 还不存在会直接报错。
  mkdir -p build
  if make > build/rt_build.log 2>&1; then ok build_cli
  else cat build/rt_build.log; bad build_cli; fi
fi

say "T0 frozen fingerprint"
# 2026-10-05 审查补：frozen.sha256 此前只写在文档里、没有任何自动化执行它。
# 现在它是验收第一关——关键文件（treemap/判卷脚本 + 高频改动的 dedup/scan/
# webserver/rules/xplat）被改动后必须显式重算 frozen.sha256，行号漂移/私改有守卫。
if sha256sum -c frozen.sha256 > build/rt_frozen.log 2>&1; then ok frozen_ok; else cat build/rt_frozen.log; bad frozen_ok; fi

say "T1 fixture scan"
$PY tools/make_fixture.py >/dev/null || bad fixture_gen
"$EXE" --dump-json "tests/fixture_data/fixture" build/rt_dump.json >/dev/null || bad dump_run
if $PY tools/fixture_check.py build/rt_dump.json > build/rt_fixturecheck.log 2>&1; then ok fixture_check 15; else cat build/rt_fixturecheck.log; bad fixture_check; fi

say "T1.5 plan modes"
if $PY tests/test_plan_check.py "$EXE" > build/rt_plancheck.log 2>&1; then ok plan_check 5; else cat build/rt_plancheck.log; bad plan_check; fi

say "T2 treemap unit"
if [ -n "$IS_WIN" ]; then
  TMFLAGS="-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1"
  TMEXE=build/test_treemap.exe
else
  TMFLAGS="-std=gnu99 -O2 -Wall -Wextra"
  TMEXE=build/test_treemap
fi
gcc $TMFLAGS -Isrc tests/test_treemap.c src/treemap.c -o "$TMEXE" 2>/dev/null || bad treemap_build
TP=$("$TMEXE" | grep -c '^TT_PASS')
TF=$("$TMEXE" | grep -c '^TT_FAIL')
if [ "$TP" -ge 9 ] && [ "$TF" = "0" ]; then ok treemap_normal "$TP"; else bad "treemap_normal(pass=$TP fail=$TF)"; fi
"$TMEXE" --bad >/dev/null 2>&1 && ok treemap_bad_mode || bad treemap_bad_mode

say "T2.5 topk unit (定长 K 小顶堆：边界 + 契约 + 反向验证)"
if [ -n "$IS_WIN" ]; then
  TKFLAGS="-std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1"
  TKEXE=build/test_topk.exe
else
  TKFLAGS="-std=gnu99 -O2 -Wall -Wextra"
  TKEXE=build/test_topk
fi
gcc $TKFLAGS -Isrc tests/test_topk.c src/topk.c -o "$TKEXE" 2>/dev/null || bad topk_build
KP=$("$TKEXE" | grep -c '^TK_PASS')
KF=$("$TKEXE" | grep -c '^TK_FAIL')
if [ "$KP" -ge 24 ] && [ "$KF" = "0" ]; then ok topk_unit "$KP"; else bad "topk_unit(pass=$KP fail=$KF)"; fi
"$TKEXE" --bad >/dev/null 2>&1 && ok topk_bad_mode || bad topk_bad_mode

say "T3 top-k"
TD=$($PY tools/fixture_check.py build/rt_dump.json 2>/dev/null | grep -cE '^PASS top_(files|dirs)')
if [ "$TD" = "2" ]; then ok topk_lists; else bad topk_lists; fi

say "T4 dedup"
"$EXE" --dup-json "tests/fixture_data/fixture" build/rt_dup.json >/dev/null || bad dup_run
if $PY tests/test_dedup_check.py build/rt_dup.json >/dev/null 2>&1; then ok dedup_check 4; else bad dedup_check; fi

say "T4b dedup cache roundtrip + hardlink"
# 2026-10-05 审查新增覆盖：① 跨运行指纹缓存开启后，第二轮结果必须与第一轮逐字节一致
# （缓存只许省读、不许改判）；② 同一数据的两个硬链接目录项不得被当成重复文件。
# 缓存目录是 xcache_dir 的"旁路邻居"：Windows=%LOCALAPPDATA%\cmchen-sonar-cache
# （刻意避开自管目录 cmchen-sonar——那间房启动/退出会整体清空）；
# POSIX=$XDG_CACHE_HOME/cmchen-sonar 或 ~/.cache/cmchen-sonar。
if [ -n "$IS_WIN" ]; then
  CBIN="$(cygpath -u "${LOCALAPPDATA:-$HOME/AppData/Local}")/cmchen-sonar-cache/dedup_cache_v2.bin"
else
  CBIN="${XDG_CACHE_HOME:-$HOME/.cache}/cmchen-sonar/dedup_cache_v2.bin"
fi
rm -f "$CBIN"
DS_DUP_CACHE=1 "$EXE" --dup-json "tests/fixture_data/fixture" build/rt_dup_a.json >/dev/null 2>&1
H1=no; [ -f "$CBIN" ] && H1=yes
DS_DUP_CACHE=1 "$EXE" --dup-json "tests/fixture_data/fixture" build/rt_dup_b.json >/dev/null 2>&1
if [ "$H1" = "yes" ] && $PY - <<'PYEOF'
import json
a = json.load(open("build/rt_dup_a.json", encoding="utf-8"))
b = json.load(open("build/rt_dup_b.json", encoding="utf-8"))
assert a == b, "缓存命中前后结果必须一致（缓存只许省读，不许改判）"
assert a["groups"], "fixture 应含重复组"
PYEOF
then ok dedup_cache_roundtrip 2; else bad dedup_cache_roundtrip; fi
rm -f "$CBIN"
HL=build/rt_hl
rm -rf "$HL"; mkdir -p "$HL"
printf 'hl-orig-0123456789abcdef' > "$HL/orig.bin"
if [ -n "$IS_WIN" ]; then
  cmd //c mklink //H "$(cygpath -w "$HL/hard.bin")" "$(cygpath -w "$HL/orig.bin")" >/dev/null 2>&1
else
  ln "$HL/orig.bin" "$HL/hard.bin" 2>/dev/null
fi
printf 'twin-aaaaaaaaaaaaaaaaaaaa' > "$HL/twin1.bin"
cp "$HL/twin1.bin" "$HL/twin2.bin"
DS_DUP_CACHE=0 "$EXE" --dup-json "$HL" build/rt_hl.json >/dev/null 2>&1
if $PY - <<'PYEOF'
import json
d = json.load(open("build/rt_hl.json", encoding="utf-8"))
members = sorted(p for g in d["groups"] for p in g["members"])
assert members == ["twin1.bin", "twin2.bin"], members
PYEOF
then ok hardlink_not_duplicated; else bad hardlink_not_duplicated; fi
rm -rf "$HL"

say "T5 tiers"
"$EXE" --tiers-json "tests/fixture_data/fixture" build/rt_tiers.json >/dev/null || bad tiers_run
if $PY tests/test_tiers_check.py build/rt_tiers.json >/dev/null 2>&1; then ok tiers_check 5; else bad tiers_check; fi

say "T6 trash"
printf 'rt probe' > build/ds_rt_probe.txt
if "$EXE" --trash "build/ds_rt_probe.txt" >/dev/null 2>&1; then ok trash_ok; else bad trash_ok; fi
if [ ! -f build/ds_rt_probe.txt ]; then ok trash_gone; else bad trash_gone; fi
"$EXE" --trash "build/definitely_missing_xyz.bin" >/dev/null 2>&1
[ $? -ne 0 ] && ok trash_missing_nonzero || bad trash_missing_nonzero
# 红线（跨平台版）：
#   ① 原始物理删除 API（DeleteFileW / unlink( / rmdir(）只许出现在平台层 xplat_*.c；
#   ② 业务侧删除原语（xunlink / xrmdir）的调用点只许在 purge.c（清自家快照/空目录）
#      与 trash_posix.c（挪进回收站的跨设备原件移除）——永久删除的闸门仍然收在一处。
if $PY - <<'PYEOF'
import pathlib, re
PLATFORM = {"xplat_win.c", "xplat_posix.c"}      # 原始原语的唯一实现处（xunlink 定义也在这）
BIZ_OK = {"purge.c", "trash_posix.c"}            # 业务侧唯一允许碰删除原语的文件
# 2026-10-05 审查补：光查"谁不许调用"不够——把实现文件整个删掉也照样绿。
# 关键链路必须真在，且关键符号必须真被引用（防止空壳文件骗过判据）。
NEED = {
    "purge.c": ["ds_purge_ex", "purge_walk"],
    "trash.c": ["ds_trash_ex", "IFileOperation_PerformOperations"],
    "trash_posix.c": ["ds_trash_ex", "write_trashinfo"],
    "webserver.c": ["delete_gate_ok", "purge_green_check"],
    "rules.c": ["rules_purge_green_ok"],
    "xplat_win.c": ["xrealpath_utf8"],
    "xplat_posix.c": ["xrealpath_utf8"],
}
for fname, syms in NEED.items():
    fp = pathlib.Path("src") / fname
    assert fp.is_file(), ("关键实现文件缺失", fname)
    ft = fp.read_text(encoding="utf-8", errors="replace")
    for sym in syms:
        assert sym in ft, ("关键符号缺失", fname, sym)
bad = []
for p in sorted(pathlib.Path("src").glob("*.c")):
    if p.name in PLATFORM:
        continue
    t = p.read_text(encoding="utf-8", errors="replace")
    if ("DeleteFileW" in t or re.search(r"(?<![A-Za-z_])unlink\s*\(", t)
            or re.search(r"(?<![A-Za-z_])rmdir\s*\(", t)):
        bad.append((p.name, "raw-delete"))
    if p.name not in BIZ_OK and (
            re.search(r"(?<![A-Za-z_])xunlink\s*\(", t) or re.search(r"(?<![A-Za-z_])xrmdir\s*\(", t)):
        bad.append((p.name, "xdelete-call"))
    # Only WebView housekeeping and the failed atomic cache publish may use it.
    quiet_calls = re.findall(r"(?<![A-Za-z_])xremove_quiet\s*\(([^)]*)\)", t)
    if p.name != "appwin.c" and quiet_calls and not (p.name == "dedup.c" and quiet_calls == ["tmp"]):
        bad.append((p.name, "xremove-call"))
    # xwipe_tree（自管目录整体清理：退出/启动时清空 %LOCALAPPDATA%\cmchen-sonar）
    # v2.4.0 注：可选的重复查找指纹缓存放旁路 cmchen-sonar-cache，刻意避开这棵自清范围。
    # 同上，只许 appwin.c 调用——它是"清自己家目录"，不是第二个删除入口
    if p.name not in {"appwin.c"} and re.search(r"(?<![A-Za-z_])xwipe_tree\s*\(", t):
        bad.append((p.name, "xwipe-call"))
assert not bad, bad
PYEOF
then ok purge_confined; else bad purge_confined; fi
# Windows 的回收实现要求 Shell 回收标志及真实操作，并拒绝 Shell 的永久删除回退。
if [ -f src/trash.c ] && grep -q "FOFX_RECYCLEONDELETE" src/trash.c &&
   grep -q "IFileOperation_PerformOperations" src/trash.c &&
   grep -q "COPYENGINE_E_RECYCLE_FORCE_NUKE" src/trash.c &&
   ! grep -qE "DeleteFileW|RemoveDirectoryW" src/trash.c; then
  ok trash_only_recycles; else bad trash_only_recycles; fi

say "T9 web accept"
if bash tools/accept_web.sh > build/rt_web_accept.log 2>&1; then
  N=$(grep -o "WEB_CREDITS=[0-9]*" build/rt_web_accept.log | tail -1 | cut -d= -f2)
  if [ -n "$N" ] && [ "$N" -gt 0 ]; then ok web_accept "$N"; else bad "web_accept(credits missing)"; fi
else
  tail -60 build/rt_web_accept.log; bad web_accept
fi

# T9c/T9d（应用窗口真开真点）是 Windows 专属：探针 app_probe.py 走 ctypes.windll，
# CDP 连的是 WebView2 调试口。macOS/Linux 的窗口冒烟在 ci.yml 里另测（xvfb/日志断言）。
if [ -n "$IS_WIN" ]; then
say "T9c app mode (无参数启动 = 应用窗口，不再开浏览器)"
# 记账口径：验收脚本自己报 APPC_CREDITS（满跑 5 项；WebView2 回退机器只有 1 项），
# 按实数记——回退场景不再冒领没跑过的断言
if bash tools/accept_app.sh > build/rt_app_accept.log 2>&1; then
  N=$(grep -o "APPC_CREDITS=[0-9]*" build/rt_app_accept.log | tail -1 | cut -d= -f2)
  if [ -n "$N" ] && [ "$N" -gt 0 ]; then ok app_accept "$N"; else bad "app_accept(credits missing)"; fi
else
  tail -40 build/rt_app_accept.log; bad app_accept
fi

say "T9d app-window UI accept (在应用窗口里真点一遍)"
# 记账口径：accept_app_ui.sh 自己报 APPUI_CREDITS——满跑 = 脚本级 4 项 + uitest 实报叶子数；
# 这台机器的 WebView2 不开调试口时降级为 1 项（SKIP 场景如实记账，不冒领）
if bash tools/accept_app_ui.sh > build/rt_app_ui_accept.log 2>&1; then
  N=$(grep -o "APPUI_CREDITS=[0-9]*" build/rt_app_ui_accept.log | tail -1 | cut -d= -f2)
  if [ -n "$N" ] && [ "$N" -gt 0 ]; then ok app_ui_accept "$N"; else bad "app_ui_accept(credits missing)"; fi
else
  tail -60 build/rt_app_ui_accept.log; [ -f build/_appui_result.json ] && tail -30 build/_appui_result.json; bad app_ui_accept
fi

say "T9k 0-residue accept (退出后自管目录必须不留东西)"
# 记账口径：accept_residue.sh 自己报 RESIDUE_CREDITS（满跑 11 项）
if bash tools/accept_residue.sh > build/rt_residue_accept.log 2>&1; then
  N=$(grep -o "RESIDUE_CREDITS=[0-9]*" build/rt_residue_accept.log | tail -1 | cut -d= -f2)
  if [ -n "$N" ] && [ "$N" -gt 0 ]; then ok residue_accept "$N"; else bad "residue_accept(credits missing)"; fi
else
  tail -40 build/rt_residue_accept.log; bad residue_accept
fi
fi

say "T9b real click accept (真点一遍删除按钮)"
# 记账口径：accept_ui.sh 自己报 UIC_CREDITS（磁盘复核 1 项 + uitest 实报叶子数）
if bash tools/accept_ui.sh > build/rt_ui_accept.log 2>&1; then
  N=$(grep -o "UIC_CREDITS=[0-9]*" build/rt_ui_accept.log | tail -1 | cut -d= -f2)
  if [ -n "$N" ] && [ "$N" -gt 0 ]; then ok ui_accept "$N"; else bad "ui_accept(credits missing)"; fi
else
  tail -40 build/rt_ui_accept.log; bad ui_accept
fi

say "T9e 空间地图接口 (面积诚实/铺满/看得见/守卫三连)"
$PY tools/test_treemap_api.py > build/rt_treemap_api.txt 2>&1
TM=$(grep -c '^TM_PASS' build/rt_treemap_api.txt)
if [ "$TM" -ge 12 ] && ! grep -q '^TM_FAIL' build/rt_treemap_api.txt; then ok treemap_api "$TM"; else tail -30 build/rt_treemap_api.txt; bad "treemap_api($TM)"; fi
# 反向验证常驻：判据自己必须能红（好响应过、六种坏响应全抓），抓不红就是判据失灵
if $PY tools/test_treemap_api.py --selftest > build/rt_treemap_selftest.txt 2>&1; then ok treemap_selftest 6; else tail -30 build/rt_treemap_selftest.txt; bad treemap_selftest; fi

say "T9f 重复文件整组处理 (真点一遍：拉栓 → 只留一份 → 磁盘复核)"
if bash tools/accept_dup.sh > build/rt_dup_accept.log 2>&1; then ok dup_bulk_ui 4; else tail -40 build/rt_dup_accept.log; bad dup_bulk_ui; fi

say "T9h 绿灯一键清理 (真点一遍：拉栓 → 整档清完 → 磁盘复核)"
if bash tools/accept_green.sh > build/rt_green_accept.log 2>&1; then ok green_bulk_ui 4; else tail -40 build/rt_green_accept.log; bad green_bulk_ui; fi

say "T9g 前端冒烟 (Node：语法 + id 对账 + 纯函数)"
if node tools/smoke_js.js > build/rt_smoke_js.txt 2>&1; then
  JS=$(grep -c '^PASS' build/rt_smoke_js.txt)
  ok js_smoke "$JS"
else
  echo "--- node tools/smoke_js.js 失败 ---"; cat build/rt_smoke_js.txt
  bad "js_smoke($(grep -c '^PASS' build/rt_smoke_js.txt))"
fi

say "T10 embedded assets (AES-256 round-trip)"
"$EXE" --assets-info > build/rt_assets.txt 2>&1
if $PY - <<'PYEOF'
import json
man = json.load(open("tools/asset_manifest.json", encoding="utf-8"))
got = {}
for line in open("build/rt_assets.txt", encoding="utf-8"):
    p = line.split()
    if p and p[0] == "ASSET":
        got[p[1]] = (int(p[2].split("=")[1]), int(p[3].split("=")[1]))
assert got, "没有解出任何资源"
assert set(got) == {"/" + k for k in man}, (sorted(got), sorted(man))
for name, v in man.items():
    assert got["/" + name] == (v["gz_len"], v["fnv1a32"]), (name, got["/" + name], v)
PYEOF
then ok assets_roundtrip; else bad assets_roundtrip; fi

# 版本号有三个手工维护的来源：resources.rc 的数字组/字符串组、app.js 的 UI_VERSION、
# README 的"当前版本"。v2.0.2 发版时就漏改了（数字组还停在 2.0.0），PE 里两组互相
# 矛盾——这断言就是那次的回归防线：漏改任何一处，这里直接红。
say "T10b 版本号三处一致 (resources.rc 数字/字符串 + UI_VERSION + README)"
if $PY - <<'PYEOF'
import re
rc = open("assets/resources.rc", encoding="utf-8").read()
fnum = re.search(r'\bFILEVERSION\s+(\d+),(\d+),(\d+),(\d+)', rc)
pnum = re.search(r'\bPRODUCTVERSION\s+(\d+),(\d+),(\d+),(\d+)', rc)
assert fnum and pnum, "resources.rc 缺 FILEVERSION/PRODUCTVERSION"
numeric = ".".join(fnum.groups())
assert numeric == ".".join(pnum.groups()), ("FILEVERSION != PRODUCTVERSION", numeric)
fv = re.search(r'VALUE "FileVersion",\s*"([^"]+)"', rc).group(1)
pv = re.search(r'VALUE "ProductVersion",\s*"([^"]+)"', rc).group(1)
assert numeric == fv == pv, ("resources.rc 数字组与字符串组矛盾", numeric, fv, pv)
js = open("web/app.js", encoding="utf-8").read()
ui = re.search(r'UI_VERSION\s*=\s*"([^"]+)"', js)
assert ui, "web/app.js 缺 UI_VERSION"
assert fv == ui.group(1) + ".0", ("界面 UI_VERSION 与 exe 版本不一致", ui.group(1), fv)
rd = open("README.md", encoding="utf-8").read()
m = re.search(r'当前版本\s+\*\*v([^*]+)\*\*', rd)
assert m and m.group(1) == ui.group(1), ("README 当前版本过期", m.group(1) if m else None, ui.group(1))
PYEOF
then ok version_sync; else bad version_sync; fi

# T10c 去重显示与云文件跳过（源码判据）：这次"100% + 1B/s 假死相"反馈挖出的四处修复
# ——roots_done 归零、状态/报告带 dup_offline、去重真跳云占位符、跳过去重时不谎报 dedup 相
# ——钉成源码闸门。
say "T10c 去重显示与云文件跳过（源码判据）"
if $PY - <<'PYEOF'
import re
ws = open("src/webserver.c", encoding="utf-8").read()
# ① 进 dedup 必须把 roots_done 归零（否则第一块盘去重期间前端显示「第 N+1/N 块盘」）
assert re.search(r'"dedup"[\s\S]{0,300}?roots_done = 0', ws), \
    "去重阶段没有把 roots_done 归零（多盘机会显示第 N+1/N 块盘）"
# ② /api/status 与 /api/report 都要各调一次计数（JSON 字段名由 accept_web 实测断言盯，
#    这里不匹配带转义引号的格式串——C 源里是 \"dup_offline\":，朴素子串必假红）
assert ws.count("dup_offline_count()") >= 2, "status/报告缺 dup_offline 输出（应有 2 处调用）"
# ③ 去重真接了云/离线跳过，且 Windows 平台层真查了联网取回标记
dd = open("src/dedup.c", encoding="utf-8").read()
assert "xfile_is_offline" in dd, "去重没接云/离线文件跳过"
xp = open("src/xplat_win.c", encoding="utf-8").read()
assert "FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS" in xp, "平台层没查联网取回标记"
# ④ 跳过去重时不许再谎报 dedup 相：跳过路径跑的是报告构建，不读文件内容。
#    谎报 dedup 会让没勾"找重复文件"的用户看到"正在找重复文件…（这一步最慢，别关）"，
#    在整盘上就是"不勾选也像卡住"的那一次假死相。
assert re.search(r'skip_dup_now \? "report" : "dedup"', ws), \
    "跳过去重时仍谎报 dedup 相（没勾找重复却显示正在找重复文件）"
# ⑤ 进度分母必须"整机一次算齐"：每进一块盘才 += 的话，跨盘百分比会倒退、
#    剩余时间变成"只按当前这块盘估"。旧写法（逐根累加）不许再出现。
assert "g_srv.bytes_total = total_denom" in ws, "进度分母没有在开扫前一次性算齐（跨盘进度会倒退）"
assert "g_srv.bytes_total += denom" not in ws, "进度分母仍在按每块盘累加（剩余时间会只按当前盘估）"
# ⑥ 去重阶段要有自己的文件流：字节冻结的这段时间，界面不能停在扫描段最后一个名字上
assert "dup_set_progress(dup_progress_cb" in ws, "去重阶段没接文件流（界面会一直显示扫描段最后那个文件名）"
assert "g_dup_ring_n = 0; g_dup_ring_i = 0;" in ws, "进相时没清掉上一段的文件名（会残留旧条目）"
assert "dup_set_progress" in open("src/dedup.c", encoding="utf-8").read(), "dedup 侧没实现进度钩子"
# ⑦ 去重进度整机化 + 并行两幕：整盘入口、工作线程、状态字段、前端消费；旧"按块盘"公式不许回归
assert "dup_run_all" in ws, "webserver 没走整盘两幕去重入口"
assert "xthread_create" in dd, "dedup 没接并行工作线程（打开文件是延迟活，实测 4 线程约 3×）"
assert "dup_progress_get" in ws and "dup_c1" in ws, "status 没输出整机去重进度（dup_c1/dup_c2）"
js = "".join(open("web/" + f, encoding="utf-8").read()
             for f in ("app.js", "ui.js", "scan.js", "panels.js", "panel_tm.js", "actions.js"))
assert "st.dup_c1_done" in js and "st.dup_c2_done" in js, "前端没消费整机去重进度字段"
assert not re.search(r'Math\.round\(9 \* st\.roots_done', js), "前端仍在按“完成几块盘”算去重进度"
PYEOF
then ok dedup_guards; else bad dedup_guards; fi

# T10d 浏览器缓存规则收窄（动态）+ 掩码表对账：安全扫描（2026-09-28）的核心修复闸门——
# 绿灯曾把整个 Chrome/Firefox 资料目录（含密码文件）判为可永久删除的"缓存"；
# 现在只认缓存子路径，且证据树里凭据文件必须落"其他"。掩码表则必须与生成器同步。
say "T10d 浏览器缓存规则收窄 + 掩码对账"
if $PY tools/gen_strblob.py --check >/dev/null 2>&1; then ok strblob_sync; else bad strblob_sync; fi
TPROBE=build/rt_tierprobe
rm -rf "$TPROBE"
mkdir -p "$TPROBE/AppData/Roaming/Mozilla/Firefox/Profiles/p1/cache2" \
         "$TPROBE/AppData/Local/Google/Chrome/User Data/Default/Cache" "$TPROBE/Templates"
$PY - "$TPROBE" <<'PYEOF'
import os, sys
r = sys.argv[1]
def w(p, n):
    with open(os.path.join(r, p), "wb") as f:
        f.write(b"x" * n)
w("AppData/Roaming/Mozilla/Firefox/Profiles/p1/logins.json", 2000)   # 凭据：绝不许绿灯
w("AppData/Roaming/Mozilla/Firefox/Profiles/p1/cache2/c.bin", 700)    # 缓存：应绿灯
w("AppData/Local/Google/Chrome/User Data/Default/Login Data", 1000)  # 凭据：绝不许绿灯
w("AppData/Local/Google/Chrome/User Data/Default/Cache/c.bin", 500)  # 缓存：应绿灯
w("Templates/t.dat", 300)                                             # 段对齐对照：不许绿灯
PYEOF
if "$EXE" --tiers-json "$TPROBE" build/rt_tierprobe.json >/dev/null 2>&1; then
  if $PY - <<'PYEOF'
import json
d = json.load(open("build/rt_tierprobe.json", encoding="utf-8"))
assert d["green"] == 1200, ("绿灯应只含缓存文件 500+700", d["green"])
assert d["total"] == 4500, ("total 与证据树不符", d["total"])
assert d["other"] >= 3000, ("密码/书签类文件不得进绿灯", d)
PYEOF
  then ok browser_tier_scope 2; else bad browser_tier_scope; fi
else bad tierprobe_run; fi
rm -rf "$TPROBE"

# T10d 目录栏说明书与程序对账：v2.2.0 裁撤「跟上次比」后，报告 §5.2 的栏目表
# 一直没人跟着改（多了已删的一栏、后面几项整体错位一格、栏目数写成 7），
# 而这条线此前没有任何判据——文档就这么悄悄烂掉了。这里把它钉成会红的闸门：
# 从 index.html 的真实侧栏数出栏目，再要求报告 §5.2 的数量、编号、栏目名逐行对得上。
say "T10e 目录栏说明书与程序对账（报告 §5.2 ↔ index.html 侧栏）"
if $PY - <<'PYEOF'
import re
h = open("web/index.html", encoding="utf-8").read()
nav = re.search(r'<nav class="side".*?</nav>', h, re.S).group(0)
items = re.findall(
    r'data-panel="([^"]+)"[^>]*>\s*<span class="no">([^<]*)</span>.*?<span class="ttl">([^<]*)</span>',
    nav, re.S)
assert items, "index.html 侧栏没解析出 nav-item"

# 「扫描进行中」是扫描时才出现的临时项（默认 hidden、编号 LIVE），不算栏目
live = [it for it in items if it[0] == "progress-card"]
assert len(live) == 1 and live[0][1] == "LIVE", ("扫描进行中这一项的编号必须是 LIVE", live)
cols = [(no.strip(), ttl.strip()) for p, no, ttl in items if p != "progress-card"]

# 编号必须从 00 连号排到底：少一栏、多一栏、插一栏、重排都会红
assert [no for no, _ in cols] == ["%02d" % i for i in range(len(cols))], \
    ("侧栏编号必须 00 连号排到底", [no for no, _ in cols])

# 「长期好习惯」常驻侧栏，但不是栏目，不该占目录位
notes = re.search(r'<div class="side-notes".*?(?=</nav>)', nav, re.S)
assert notes, "index.html 侧栏里找不到「长期好习惯」那块"
assert "nav-item" not in notes.group(0), "「长期好习惯」被写成了 nav-item"

rd = open("docs/课程设计报告.md", encoding="utf-8").read()
sec = rd[rd.index("### 5.2"):rd.index("### 5.3")]

# ① 报告 §5.2 说的栏目数必须等于侧栏实际栏目数
m = re.search(r'栏目一共 \*\*(\d+)\s*项\s*\+\s*一个扫描时的临时项\*\*', sec)
assert m, "报告 §5.2 找不到「栏目一共 N 项 + 一个扫描时的临时项」"
assert int(m.group(1)) == len(cols), \
    ("报告 §5.2 写的栏目数与 index.html 对不上", "报告=%s" % m.group(1), "侧栏=%d" % len(cols))

# ② 报告 §5.2 表格的（编号, 栏目名）必须与侧栏逐行一致
rows = re.findall(r'^\|\s*(\d\d|LIVE)\s*\|\s*\*{0,2}([^|*]+?)\*{0,2}\s*(?:（[^|]*）)?\s*\|', sec, re.M)
norm = lambda s: re.sub(r"\s+", "", s)
want = [(no, norm(t)) for no, t in cols]
got = [(no, norm(t)) for no, t in rows if no != "LIVE"]
assert got == want, ("报告 §5.2 的栏目表与侧栏不一致", "侧栏=%s" % (want,), "报告=%s" % (got,))
PYEOF
then ok nav_doc_sync; else bad nav_doc_sync; fi

# T11/T11b 扫的是 PE 字节与 UTF-16 版本串——只对 Windows 产物有意义。
# POSIX 产物的等价物：编译期已无界面明文（源码侧同一套加密链），此处不重复断言。
if [ -n "$IS_WIN" ]; then
say "T11 exe no plaintext (反爬)"
if $PY - <<'PYEOF'
d = open("build/cmchen-sonar.exe", "rb").read()
# 界面源码特征串 / 密钥原文 / 未加密的 gzip 流，一个都不该在 exe 里出现
# （"<!DOCTYPE html" 不算：403 拒绝页本身是 C 里的一段静态串，不是界面源码）
for needle in (b"data-field=", b'id="toasts"', b"t-chev",
               b"@media (prefers-color-scheme", b"cmchen-sonar/web/assets",
               b"prefers-reduced-motion"):
    assert needle not in d, needle
assert b"\x1f\x8b\x08\x00" not in d, "exe 里残留未加密的 gzip 流"
PYEOF
then ok exe_no_plaintext; else bad exe_no_plaintext; fi

say "T11b exe version info (含中文，防 windres 代码页回退)"
if $PY - <<'PYEOF'
import re
rc = open("assets/resources.rc", encoding="utf-8").read()
ver = re.search(r'VALUE "FileVersion",\s*"([^"]+)"', rc).group(1)
d = open("build/cmchen-sonar.exe", "rb").read()
# 版本串与中文描述在 PE 里都是 UTF-16LE；漏掉 --codepage=65001 时中文会被 windres 丢掉
for s in (ver, "cmchen-sonar.exe", "cmchen Sonar - 磁盘空间管家"):
    assert s.encode("utf-16-le") in d, s
PYEOF
then ok exe_version_info; else bad exe_version_info; fi

fi
say "T13 promise guards (注释承诺 -> 可失败断言) + doc sync"
# 2026-10-05 外部严苛评审 §7.11 的铁律落地：注释/文档里的每一个承诺，都应该是一条
# 可失败的断言。这里钉住六处"曾经只有承诺、没有守卫"的地方，加上文档易变数字对账。
if $PY - <<'PYEOF'
import pathlib
root = pathlib.Path(".")
src = lambda n: (root / "src" / n).read_text(encoding="utf-8", errors="replace")
# ① wcscat：注释里的守卫承诺必须是真的——裸 wcscat 调用一个都不许有
appwin = src("appwin.c")
assert appwin.count("wcscat(") == 0, "appwin.c 出现裸 wcscat 调用（拼接越界风险回来了）"
# ② 去重运行缓存应在正常结束及取消时释放。
dd = src("dedup.c")
run = dd.split("int dup_run_all(", 1)[1].split("/* 单盘包装", 1)[0]
success, cancelled = run.split("\nabort:", 1)
assert "dcache_release();" in success and "dcache_release();" in cancelled
assert "g_dc_run_cap = g_dc_run_n = 0;" in dd, "去重缓存没有清空运行计数"
# ③ 引导码一次性：?t= 首次导航后必须作废
assert "g_bootstrap_spent" in src("webserver.c"), "引导码一次性不见了"
# ④ 删除授权必须解析真实路径（junction 闸门两平台都在）
assert "xrealpath_utf8" in src("xplat_win.c") and "xrealpath_utf8" in src("xplat_posix.c")
assert "delete_gate_ok" in src("webserver.c")
# ⑤ 前端轮询"下一拍自然重试"：失联分支必须重排轮询
scan = (root / "web" / "scan.js").read_text(encoding="utf-8")
i = scan.find("if (!st)")
j = scan.find("setTimeout(pollStatus", i) if i >= 0 else -1
assert i >= 0 and 0 <= j - i < 900, "轮询失联分支不重排（一次抖动就永久停摆）"
# ⑥ 答辩发言稿承诺：不许再出现旧假话的起头；永久删除的例外必须写明
h = (root / "docs" / "答辩发言稿.md").read_text(encoding="utf-8")
assert "整个代码里没有" not in h, "发言稿又出现旧假承诺"
assert "永久删除" in h, "发言稿没写清永久删除的例外口径"
PYEOF
then ok promise_guards; else bad promise_guards; fi

if $PY tools/doc_sync_check.py > build/rt_doc_sync.log 2>&1; then ok doc_sync 18; else cat build/rt_doc_sync.log; bad doc_sync; fi

say "T12 trash diagnostics"
"$EXE" --trash "build/definitely_missing_xyz.bin" > build/rt_trash_gone.txt 2>&1
grep -q "code=gone" build/rt_trash_gone.txt && ok trash_gone_code || bad trash_gone_code
if [ -n "$IS_WIN" ]; then TRASH_ROOT="D:/"; else TRASH_ROOT="/"; fi
"$EXE" --trash "$TRASH_ROOT" > build/rt_trash_root.txt 2>&1
grep -q "code=badpath" build/rt_trash_root.txt && ok trash_root_refused || bad trash_root_refused
printf 'rt probe2' > build/ds_rt_probe2.txt
"$EXE" --trash "build/ds_rt_probe2.txt" >/dev/null 2>&1 && ok trash_ok_code || bad trash_ok_code
[ ! -f build/ds_rt_probe2.txt ] && ok trash_probe2_gone || bad trash_probe2_gone

echo
if [ "$FAIL" = "0" ]; then
  # 双口径（承外部审查裁决）：assertions=加权条目数（含子脚本自报的真实计数）、
  # units=判定单元（ok 站点）数——只报一个数会让人分不清"240 是数出来的还是配出来的"。
  echo "ALL PASS assertions=$CHECKS units=$PASS skipped=0"
else
  echo "SOMETHING FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
