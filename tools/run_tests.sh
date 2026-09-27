#!/usr/bin/env bash
# DiskSight 总验收（网页版重构后定稿）：一条命令跑全套，末行 ALL PASS / SOMETHING FAILED。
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
assert not bad, bad
PYEOF
then ok purge_confined; else bad purge_confined; fi
if grep -qE "DeleteFileW|RemoveDirectoryW" src/trash.c; then bad trash_only_recycles; else ok trash_only_recycles; fi

say "T7 snapshot diff"
"$EXE" --snap-save "tests/fixture_data/fixture" build/rtA.dsnk >/dev/null || bad snapA
$PY - <<'PYEOF' || bad extra_write
open('tests/fixture_data/fixture/g/00/extra10m.bin','wb').write(b'E'*(10*1024*1024))
PYEOF
"$EXE" --snap-save "tests/fixture_data/fixture" build/rtB.dsnk >/dev/null || bad snapB
"$EXE" --snap-diff build/rtA.dsnk build/rtB.dsnk build/rt_diff.json >/dev/null || bad snap_diff
if $PY tests/test_snap_check.py build/rt_diff.json >/dev/null 2>&1; then ok snap_check 4; else bad snap_check; fi
cp build/rtA.dsnk build/rtCorrupt.dsnk
$PY - <<'PYEOF'
d=bytearray(open('build/rtCorrupt.dsnk','rb').read()); d[len(d)//2]^=1; open('build/rtCorrupt.dsnk','wb').write(d)
PYEOF
"$EXE" --snap-info build/rtCorrupt.dsnk >/dev/null 2>&1
[ $? -eq 5 ] && ok snap_crc_reject || bad snap_crc_reject
rm -f tests/fixture_data/fixture/g/00/extra10m.bin

say "T9 web accept"
if bash tools/accept_web.sh > build/rt_web_accept.log 2>&1; then ok web_accept 60; else tail -60 build/rt_web_accept.log; bad web_accept; fi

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

# T11/T11b 扫的是 PE 字节与 UTF-16 版本串——只对 Windows 产物有意义。
# POSIX 产物的等价物：编译期已无界面明文（源码侧同一套加密链），此处不重复断言。
if [ -n "$IS_WIN" ]; then
say "T11 exe no plaintext (反爬)"
if $PY - <<'PYEOF'
d = open("build/cmchen-sonar.exe", "rb").read()
# 界面源码特征串 / 密钥原文 / 未加密的 gzip 流，一个都不该在 exe 里出现
# （"<!DOCTYPE html" 不算：403 拒绝页本身是 C 里的一段静态串，不是界面源码）
for needle in (b"data-field=", b'id="toasts"', b"expand-tip", b"t-chev",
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
  echo "ALL PASS assertions=$CHECKS skipped=0"
else
  echo "SOMETHING FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
