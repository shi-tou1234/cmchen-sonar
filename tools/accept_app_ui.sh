#!/usr/bin/env bash
# Windows-only：探针 app_probe.py 走 ctypes.windll，CDP 连 WebView2 调试口；
# macOS/Linux 不跑本脚本（run_tests.sh 有 IS_WIN 守卫，窗口冒烟在 ci.yml 另测）。
# 应用窗口里"真跑一遍流程"：给应用开远程调试口（DS_WEBVIEW_DEBUG_PORT），
# 用同一套 CDP 脚本点进应用窗口里的界面：扫描 → 展开绿灯卡 → 真点两下删除 → 核对磁盘。
# 这一步补上"应用模式的交互到底通不通"——只看窗口画出来了是不够的。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出：CI 的 Windows 控制台默认 cp1252，print 一遇中文直接抛异常，
# 会把"逻辑其实已经通过"的断言炸成 FAIL（首轮 CI 十几个红灯全是这么来的）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
PY=$(command -v python3 || echo python)
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }

ROOT=build/appui
PROBE="$ROOT/proj/cache/temp"
# 不替用户强杀所有同名实例（用户开着的窗口可能在跑删除作业）：等上一轮退场，等不到就明说
for i in $(seq 1 20); do
  tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" || break
  sleep 0.5
done
tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" && { echo "APP UI ACCEPT FAILED: 检测到正在运行的 cmchen-sonar.exe——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
sleep 1
rm -rf "$ROOT"; mkdir -p "$PROBE"
mkdir -p "$PROBE/sub/temp"
head -c 400000 /dev/urandom > "$PROBE/a.bin"
head -c 200000 /dev/urandom > "$PROBE/b.bin"
head -c  90000 /dev/urandom > "$PROBE/sub/temp/deep.bin"   # 嵌套：验证删父目录后子行联动

# 用 DS_APP_ROOT 让应用启动时自动扫这个目录（省得脚本去点模式按钮）
DS_WEBVIEW_DEBUG_PORT=9444 DS_APP_ROOT="$ROOT" ./build/cmchen-sonar.exe > build/_appui.log 2>&1 &
sleep 9
PID=$(python -c "
import subprocess
o = subprocess.run(['tasklist','/FI','IMAGENAME eq cmchen-sonar.exe','/FO','CSV'],capture_output=True).stdout.decode('mbcs','replace')
ls=[l.split(',')[1].strip('\"') for l in o.splitlines()[1:] if l.startswith('\"')]
print(ls[0] if ls else '')")
[ -z "$PID" ] && { echo "FAIL app_ui_up（进程没起来）"; cat build/_appui.log; exit 1; }
echo "$(python tools/app_probe.py "$PID" 2>&1)"
python - "$PID" <<'PYEOF' && ok app_window_ok || bad app_window_ok
import json, subprocess, sys
out = subprocess.run([sys.executable, "tools/app_probe.py", sys.argv[1]], capture_output=True, text=True).stdout
d = json.loads(out)
assert d.get("app_window") and d.get("title_ok") and d.get("painted"), d
PYEOF

# 连之前先留现场：调试口连没连上、msedgewebview2 的启动命令行里到底有没有
# --remote-debugging-port——上一轮 CI 就是"窗口全 PASS、唯独口不开"，没凭据只能猜
PORT=$(grep -o "APP_WEBVIEW_DEBUG_PORT [0-9]*" build/_appui.log | awk '{print $2}')
$PY - "$PORT" <<'PYDIAG' || true
import socket, subprocess, sys
port = int(sys.argv[1] or 0)
print("DIAG port =", port)
for host in ("127.0.0.1", "::1"):
    try:
        s = socket.create_connection((host, port), timeout=1.5); s.close()
        print("DIAG connect", host, "-> OK")
    except Exception as e:
        print("DIAG connect", host, "->", repr(e))
try:
    out = subprocess.run(
        ["powershell", "-NoProfile", "-Command",
         "Get-CimInstance Win32_Process -Filter \"Name='msedgewebview2.exe'\" | ForEach-Object { $_.CommandLine }"],
        capture_output=True, text=True, timeout=40).stdout
    lines = [l for l in out.splitlines() if l.strip()]
    if not lines:
        print("DIAG webview2: no process found")
    for l in lines[:6]:
        print("DIAG webview2 cmdline:", l[:500])
except Exception as e:
    print("DIAG ps failed:", repr(e))
PYDIAG
# 调试口"真开没开"不再看日志自述——直接探：/json/list 里得真的有页面。
# 旧判据（日志里出现了端口号）是"意图"，和后面"真点"一强一弱，出过假绿：
# 口没开、日志照写、debug_port_on 照 PASS、点击段全没验成就收工。
# 现在 debug_port_on PASS = 口真的开着、页面真的在；探不通就走降级，不矛盾。
CAP=$($PY - "$PORT" <<'PYCAP'
import json, sys, time, urllib.request
for _ in range(6):          # 页面注册有先后：探 6 次 × 1s
    try:
        lst = json.load(urllib.request.urlopen("http://localhost:%s/json/list" % sys.argv[1], timeout=3))
        if [t for t in lst if t.get("type") == "page"]:
            print("OK"); sys.exit(0)
    except Exception:
        pass
    time.sleep(1)
print("DOWN")
PYCAP
)
if [ "$CAP" = "OK" ]; then
  ok debug_port_on
  UIOUT=build/_appui_result.json
  $PY tools/uitest_cdp.py 0 "" "$PORT" --app-mode > "$UIOUT" 2>&1
  RC=$?
  tail -20 "$UIOUT"
  # 能力已证实：这一段挂了就是功能故障，没有降级可言
  [ "$RC" = "0" ] && ok app_ui_clicked || bad "app_ui_clicked(rc=$RC)"
  [ ! -d "$PROBE" ] && ok app_delete_worked || bad app_delete_worked
  UA=$(grep -o "UITEST_ASSERTIONS=[0-9]*" "$UIOUT" | tail -1 | cut -d= -f2)
else
  # 实测结论：本机 WebView2 153 会带上 --remote-debugging-port，CI runner 的 152 会吃掉它
  # （命令行里根本没有这个参数，证据在上方 DIAG/APP_WV2_ARGS）。端口不开就点不进去——
  # 这是环境差异不是功能故障：窗口/标题/画面探测已 PASS，「窗口内真点」这一段降级跳过，
  # 同一套 CDP 脚本在 accept_ui（headless Edge）里照跑，本地 WebView2 正常时也全量跑。
  echo "APP_UI_SKIP_CDP: 此环境的 WebView2 未开放调试口，跳过「窗口内真点」段（证据见上方 DIAG/APP_WV2_ARGS）"
  echo "SKIP debug_port_on（口没开：环境无此能力）"
  echo "SKIP app_ui_clicked（随上一条跳过）"
  echo "SKIP app_delete_worked（随上一条跳过）"
fi
# 如实报账给 run_tests.sh：满跑 = 脚本级 4 项 + uitest 实报的叶子判据数（app 模式 11）；
# 降级 = 只有 app_window_ok 那 1 项。skip 场景不再冒领没跑过的断言——
# 旧口径给 T9d 记死 13 条，口没开时 11 条一条没验也算全过，就是那次假绿的源头。
CREDITS=$PASS
[ "$CAP" = "OK" ] && CREDITS=$((PASS + ${UA:-0}))
echo "APPUI_CREDITS=$CREDITS"

# 只收自己那份：$PID 是探到的本体进程号。
# 走正常关窗（WM_CLOSE）而不是硬杀：这样应用会跑完它自己的退出收尾——
# 其中一步是清空 %LOCALAPPDATA%\cmchen-sonar（自管目录 0 残留口径），验收跑完不留现场。
# v2.4.0 注：用户勾选的重复查找指纹缓存在旁路 cmchen-sonar-cache（默认不勾、不留痕），不在本验收范围内。
# 关不掉再硬杀兜底（CI 上别为了优雅而卡住）。
if [ -n "$PID" ]; then
  $PY tools/app_probe.py "$PID" --close >/dev/null 2>&1
  for i in $(seq 1 60); do tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" || break; sleep 0.5; done
  tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" && taskkill //F //PID "$PID" >/dev/null 2>&1
fi
rm -rf "$ROOT"
echo
if [ "$FAIL" = "0" ]; then echo "APP UI ACCEPT PASS ($PASS)"; else echo "APP UI ACCEPT FAILED: $FAIL (pass=$PASS)"; exit 1; fi
