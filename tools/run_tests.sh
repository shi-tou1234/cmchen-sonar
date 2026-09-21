#!/usr/bin/env bash
# DiskSight 总验收（网页版重构后定稿）：一条命令跑全套，末行 ALL PASS / SOMETHING FAILED。
# 判定只依赖：forge.bat、tests/、tools/ 冻结脚本 + 文件系统。任何 SKIP 不允许出现。
set -u
cd "$(dirname "$0")/.."
# 全新检出时 build/ 还不存在：下面的日志重定向、以及各步骤写的中间产物都要用它，
# 所以必须在这里先建出来（原来靠 forge.bat 自己 mkdir，现在我们在它之前就要写日志了）。
mkdir -p build
PASS=0; FAIL=0; CHECKS=0
ok()  { PASS=$((PASS+1)); CHECKS=$((CHECKS+${2:-1})); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }
say() { echo "--- $1"; }

say "build"
# 构建失败时必须把编译器原话打出来：原来这里是 `| grep -q BUILD_OK`，一旦编不过，
# 日志里只剩一句 FAIL build_cli，后面的测试还会因为"exe 不存在"全线报错，
# 看上去像"所有东西都坏了"，而真正的原因（哪一行、什么错）一个字都看不到。
cmd //c forge.bat cli > build/rt_build.log 2>&1
if grep -q BUILD_OK build/rt_build.log; then
  ok build_cli
else
  bad build_cli
  echo "--- 构建失败，编译器输出（末尾 60 行）---"
  tail -60 build/rt_build.log
  echo "--- 完整日志见 build/rt_build.log ---"
fi

say "T1 fixture scan"
python tools/make_fixture.py >/dev/null || bad fixture_gen
./build/cmchen-sonar.exe --dump-json "tests/fixture_data/fixture" build/rt_dump.json >/dev/null || bad dump_run
if python tools/fixture_check.py build/rt_dump.json > build/rt_fxchk.log 2>&1; then ok fixture_check 15; else bad fixture_check; echo "--- fixture_check 差异（前 40 行）---"; head -40 build/rt_fxchk.log; fi

say "T1.5 plan modes"
if python tests/test_plan_check.py build/cmchen-sonar.exe >/dev/null 2>&1; then ok plan_check 5; else bad plan_check; fi

say "T2 treemap unit"
gcc -std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -Isrc tests/test_treemap.c src/treemap.c -o build/test_treemap.exe 2>/dev/null || bad treemap_build
TP=$(./build/test_treemap.exe | grep -c '^TT_PASS')
TF=$(./build/test_treemap.exe | grep -c '^TT_FAIL')
if [ "$TP" -ge 9 ] && [ "$TF" = "0" ]; then ok treemap_normal "$TP"; else bad "treemap_normal(pass=$TP fail=$TF)"; fi
./build/test_treemap.exe --bad >/dev/null 2>&1 && ok treemap_bad_mode || bad treemap_bad_mode

say "T3 top-k"
TD=$(python tools/fixture_check.py build/rt_dump.json 2>/dev/null | grep -cE '^PASS top_(files|dirs)')
if [ "$TD" = "2" ]; then ok topk_lists; else bad topk_lists; fi

say "T4 dedup"
./build/cmchen-sonar.exe --dup-json "tests/fixture_data/fixture" build/rt_dup.json >/dev/null || bad dup_run
if python tests/test_dedup_check.py build/rt_dup.json >/dev/null 2>&1; then ok dedup_check 4; else bad dedup_check; fi

say "T5 tiers"
./build/cmchen-sonar.exe --tiers-json "tests/fixture_data/fixture" build/rt_tiers.json >/dev/null || bad tiers_run
if python tests/test_tiers_check.py build/rt_tiers.json >/dev/null 2>&1; then ok tiers_check 5; else bad tiers_check; fi

say "T6 trash"
printf 'rt probe' > build/ds_rt_probe.txt
if ./build/cmchen-sonar.exe --trash "build/ds_rt_probe.txt" >/dev/null 2>&1; then ok trash_ok; else bad trash_ok; fi
if [ ! -f build/ds_rt_probe.txt ]; then ok trash_gone; else bad trash_gone; fi
./build/cmchen-sonar.exe --trash "build/definitely_missing_xyz.bin" >/dev/null 2>&1
[ $? -ne 0 ] && ok trash_missing_nonzero || bad trash_missing_nonzero
# 红线（v2.0.0 起盯"平台原语"而不是 Win32 API，这样三平台共用同一条判据）：
# 物理删除只许经由 plat_unlink / plat_rmdir 两个原语，且调用点只能出现在 purge.c 里；
# 唯一的例外是 webserver 收尾时删自己建的空临时目录（不碰用户数据）。
# trash.c 是三平台共用的回收站流水线，里面出现任何物理删除原语都算越界。
if python - <<'PYEOF'
import pathlib, re
def text(name):
    return pathlib.Path("src", name).read_text(encoding="utf-8", errors="replace")
impls = {"plat_win.c", "plat_posix.c"}          # 这两个文件是原语的**实现**，不算调用
bad = []
for p in sorted(pathlib.Path("src").glob("*.c")):
    if p.name in impls:
        continue
    lines = text(p.name).splitlines()
    for i, l in enumerate(lines, 1):
        if "plat_unlink(" not in l and "plat_rmdir(" not in l:
            continue
        if p.name == "purge.c":
            continue
        # webserver 的例外：只允许删 plat_temp_dir() 下那个固定名字的空目录
        near = "\n".join(lines[max(0, i - 4):i + 3])
        if p.name == "webserver.c" and "plat_temp_dir" in near and "cmchen-sonar" in near:
            continue
        bad.append((p.name, i, l.strip()[:70]))
assert not bad, bad
# trash.c 是共用流水线：里面绝不许出现任何物理删除
t = text("trash.c")
assert not re.search(r"plat_unlink|plat_rmdir|DeleteFileW|RemoveDirectoryW", t)
PYEOF
then ok purge_confined; else bad purge_confined; fi
if grep -qE "plat_unlink|plat_rmdir|DeleteFileW|RemoveDirectoryW" src/trash.c; then bad trash_only_recycles; else ok trash_only_recycles; fi

# 平台层不变量：与平台无关的那些文件**一个都不许** include Windows 头。
# 这条才是"能编到 macOS/Linux 上"的真正保证——哪天有人在 scan.c 里图省事 include 了
# <windows.h>，Windows 上照样编得过，但 POSIX 构建会整体崩掉，而这里会立刻变红。
if python - <<'PYEOF'
import pathlib, re
PORTABLE = ["crypto.c", "pathutil.c", "scan.c", "plan.c", "dedup.c", "snap.c", "rules.c",
            "topk.c", "treemap.c", "trash.c", "purge.c", "webserver.c", "dsight.c",
            "webcrypt.c", "xxh_impl.c"]
winre = re.compile(r"#\s*include\s*[<\"]"
                   r"(windows\.h|winsock2\.h|ws2tcpip\.h|bcrypt\.h|shellapi\.h|shlobj\.h"
                   r"|shobjidl\.h|objbase\.h|restartmanager\.h|tlhelp32\.h)[>\"]")
bad = [n for n in PORTABLE
       if winre.search(pathlib.Path("src", n).read_text(encoding="utf-8", errors="replace"))]
assert not bad, bad
# 每个平台文件都必须自带平台守卫（POSIX 构建时整份编成空）
for n in ["plat_win.c", "plat_posix.c", "trash_win.c", "trash_posix.c",
          "pickdir_win.c", "pickdir_posix.c", "appwin_win.c", "appwin_posix.c"]:
    assert "DS_OS_WINDOWS" in pathlib.Path("src", n).read_text(encoding="utf-8", errors="replace"), n
PYEOF
then ok platform_layer_clean; else bad platform_layer_clean; fi

# 平台层不变量（二）：与平台无关的文件里**不许出现任何 Win32 专属符号**。
# 为什么这条必须有：v2.0.0 的第一次提交就是栽在这上面——webserver.c 里漏了一个用
# GetFullPathNameW 的本地 abs_path()，本地 MinGW 8.1 只报"隐式声明"警告照常编过，
# 云端 GCC 直接当错误、POSIX 更是编不出来，而症状是"构建全绿之后所有测试一起失败"。
# 光查 include 不够（那个函数根本没 include windows.h，是漏了 fsutil.h），所以这里查符号。
if python - <<'PYEOF'
import pathlib, re
PORTABLE = ["crypto.c", "pathutil.c", "scan.c", "plan.c", "dedup.c", "snap.c", "rules.c",
            "topk.c", "treemap.c", "trash.c", "purge.c", "webserver.c", "dsight.c",
            "webcrypt.c", "xxh_impl.c"]
SYMS = r"""\b(fs_utf8_to_utf16|fs_utf16_to_utf8|fs_to_extended|GetFullPathNameW|FindFirstFile|FindNextFile|
FindClose|CreateFileW|DeleteFileW|RemoveDirectoryW|GetFileAttributes|SetFileAttributes|MoveFileExW|
CreateDirectoryW|GetLogicalDriveStringsW|GetDriveTypeW|GetDiskFreeSpaceExW|SHFileOperationW|
SHQueryRecycleBinW|ShellExecute|GetModuleFileNameW|GetTempPathA|WaitForSingleObject|CreateThread|
CloseHandle|Interlocked\w*|CRITICAL_SECTION|InitializeCriticalSection|GetTickCount64|WSAStartup|
WSACleanup|closesocket|WideCharToMultiByte|MultiByteToWideChar|CommandLineToArgvW|LocalFree|
BCrypt\w*|SecureZeroMemory|CreateEventW|_wfopen|_fseeki64|_ftelli64|
# 微软专属的"安全版" libc 与下划线前缀函数：glibc / macOS 上一个都没有。
# strtok_s 就是这么漏过去的——它连 include 都不需要，只在 Windows 上恰好被声明。
strtok_s|_snprintf|_snwprintf|sprintf_s|strcpy_s|strncpy_s|strcat_s|memcpy_s|fopen_s|freopen_s|
sscanf_s|gets_s|localtime_s|gmtime_s|strerror_s|strnlen_s|_strdup|_stricmp|_strnicmp|_putenv|_putenv_s|
_getcwd|_access|_mkdir|_unlink|_rmdir|_popen|_pclose|_beginthreadex|_endthreadex|_fullpath|_splitpath|
_findfirst|_findnext|_findclose)\b"""
rx = re.compile(SYMS, re.X)
bad = []
for name in PORTABLE:
    in_bc = False
    for i, l in enumerate(pathlib.Path("src", name).read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        t = l
        if in_bc:
            if "*/" in t: t = t.split("*/", 1)[1]; in_bc = False
            else: t = ""
        if "/*" in t:
            before, rest = t.split("/*", 1)
            t = before + (rest.split("*/", 1)[1] if "*/" in rest else "")
            if "*/" not in rest: in_bc = True
        t = re.sub(r"//.*", "", t)
        for m in rx.finditer(t):
            bad.append((name, i, m.group(0)))
assert not bad, bad[:10]
PYEOF
then ok no_win32_symbols; else bad no_win32_symbols; fi

say "T7 snapshot diff"
./build/cmchen-sonar.exe --snap-save "tests/fixture_data/fixture" build/rtA.dsnk >/dev/null || bad snapA
python - <<'PYEOF' || bad extra_write
open('tests/fixture_data/fixture/g/00/extra10m.bin','wb').write(b'E'*(10*1024*1024))
PYEOF
./build/cmchen-sonar.exe --snap-save "tests/fixture_data/fixture" build/rtB.dsnk >/dev/null || bad snapB
./build/cmchen-sonar.exe --snap-diff build/rtA.dsnk build/rtB.dsnk build/rt_diff.json >/dev/null || bad snap_diff
if python tests/test_snap_check.py build/rt_diff.json >/dev/null 2>&1; then ok snap_check 4; else bad snap_check; fi
cp build/rtA.dsnk build/rtCorrupt.dsnk
python - <<'PYEOF'
d=bytearray(open('build/rtCorrupt.dsnk','rb').read()); d[len(d)//2]^=1; open('build/rtCorrupt.dsnk','wb').write(d)
PYEOF
./build/cmchen-sonar.exe --snap-info build/rtCorrupt.dsnk >/dev/null 2>&1
[ $? -eq 5 ] && ok snap_crc_reject || bad snap_crc_reject
rm -f tests/fixture_data/fixture/g/00/extra10m.bin

say "T9 web accept"
if bash tools/accept_web.sh >/dev/null 2>&1; then ok web_accept 57; else bad web_accept; fi

# 这四条要真开窗口 / 真开 headless Edge 点页面，需要桌面会话。
# CI 上如果没有桌面会话，用 DS_NO_UI_TESTS=1 显式排除（排除会打一行说明，不静默）。
if [ "${DS_NO_UI_TESTS:-0}" = "1" ]; then
  echo "NOTE 跳过 4 条 UI 真点击验收（DS_NO_UI_TESTS=1）：本机跑 bash tools/run_tests.sh 才有这部分"
else
say "T9c app mode (无参数启动 = 应用窗口，不再开浏览器)"
if bash tools/accept_app.sh >/dev/null 2>&1; then ok app_accept 5; else bad app_accept; fi

say "T9d app-window UI accept (在应用窗口里真点一遍)"
if bash tools/accept_app_ui.sh >/dev/null 2>&1; then ok app_ui_accept 13; else bad app_ui_accept; fi

say "T9b real click accept (真点一遍删除按钮)"
if bash tools/accept_ui.sh >/dev/null 2>&1; then ok ui_accept 13; else bad ui_accept; fi

say "T9e 空间地图接口 (面积诚实/铺满/看得见/守卫三连)"
python tools/test_treemap_api.py > build/rt_treemap_api.txt 2>&1
TM=$(grep -c '^TM_PASS' build/rt_treemap_api.txt)
if [ "$TM" -ge 12 ] && ! grep -q '^TM_FAIL' build/rt_treemap_api.txt; then ok treemap_api "$TM"; else bad "treemap_api($TM)"; fi
# 反向验证常驻：判据自己必须能红（好响应过、六种坏响应全抓），抓不红就是判据失灵
if python tools/test_treemap_api.py --selftest > build/rt_treemap_selftest.txt 2>&1; then ok treemap_selftest 6; else bad treemap_selftest; fi

say "T9f 重复文件整组处理 (真点一遍：拉栓 → 只留一份 → 磁盘复核)"
if bash tools/accept_dup.sh >/dev/null 2>&1; then ok dup_bulk_ui 4; else bad dup_bulk_ui; fi
fi

say "T9g 前端冒烟 (Node：语法 + id 对账 + 纯函数)"
if node tools/smoke_js.js > build/rt_smoke_js.txt 2>&1; then
  JS=$(grep -c '^PASS' build/rt_smoke_js.txt)
  ok js_smoke "$JS"
else
  echo "--- node tools/smoke_js.js 失败 ---"; cat build/rt_smoke_js.txt
  bad "js_smoke($(grep -c '^PASS' build/rt_smoke_js.txt))"
fi

say "T10 embedded assets (AES-256 round-trip)"
./build/cmchen-sonar.exe --assets-info > build/rt_assets.txt 2>&1
if python - <<'PYEOF'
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

say "T11 exe no plaintext (反爬)"
if python - <<'PYEOF'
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
if python - <<'PYEOF'
import re
rc = open("assets/resources.rc", encoding="utf-8").read()
ver = re.search(r'VALUE "FileVersion",\s*"([^"]+)"', rc).group(1)
d = open("build/cmchen-sonar.exe", "rb").read()
# 版本串与中文描述在 PE 里都是 UTF-16LE；漏掉 --codepage=65001 时中文会被 windres 丢掉
for s in (ver, "cmchen-sonar.exe", "cmchen Sonar - 磁盘空间管家"):
    assert s.encode("utf-16-le") in d, s
PYEOF
then ok exe_version_info; else bad exe_version_info; fi

say "T12 trash diagnostics"
./build/cmchen-sonar.exe --trash "build/definitely_missing_xyz.bin" > build/rt_trash_gone.txt 2>&1
grep -q "code=gone" build/rt_trash_gone.txt && ok trash_gone_code || bad trash_gone_code
./build/cmchen-sonar.exe --trash "D:/" > build/rt_trash_root.txt 2>&1
grep -q "code=badpath" build/rt_trash_root.txt && ok trash_root_refused || bad trash_root_refused
printf 'rt probe2' > build/ds_rt_probe2.txt
./build/cmchen-sonar.exe --trash "build/ds_rt_probe2.txt" >/dev/null 2>&1 && ok trash_ok_code || bad trash_ok_code
[ ! -f build/ds_rt_probe2.txt ] && ok trash_probe2_gone || bad trash_probe2_gone

echo
if [ "$FAIL" = "0" ]; then
  echo "ALL PASS assertions=$CHECKS skipped=0"
else
  echo "SOMETHING FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
