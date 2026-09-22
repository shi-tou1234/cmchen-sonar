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
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }

ROOT=build/appui
PROBE="$ROOT/proj/cache/temp"
taskkill //F //IM cmchen-sonar.exe >/dev/null 2>&1
sleep 1
rm -rf "$ROOT"; mkdir -p "$PROBE"
mkdir -p "$PROBE/sub/tempx"
head -c 400000 /dev/urandom > "$PROBE/a.bin"
head -c 200000 /dev/urandom > "$PROBE/b.bin"
head -c  90000 /dev/urandom > "$PROBE/sub/tempx/deep.bin"   # 嵌套：验证删父目录后子行联动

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

# 用 CDP 连应用窗口里的 WebView2（它自己开着调试端口），照 accept_ui 那套点一遍
PORT=$(grep -o "APP_WEBVIEW_DEBUG_PORT [0-9]*" build/_appui.log | awk '{print $2}')
[ -n "$PORT" ] && ok debug_port_on || bad debug_port_on
sleep 2
python tools/uitest_cdp.py 0 "" "$PORT" --app-mode > build/_appui_result.json 2>&1
RC=$?
[ "$RC" = "0" ] && ok app_ui_clicked || bad "app_ui_clicked(rc=$RC)"
cat build/_appui_result.json | tail -20
[ ! -d "$PROBE" ] && ok app_delete_worked || bad app_delete_worked

taskkill //F //IM cmchen-sonar.exe >/dev/null 2>&1
rm -rf "$ROOT"
echo
if [ "$FAIL" = "0" ]; then echo "APP UI ACCEPT PASS ($PASS)"; else echo "APP UI ACCEPT FAILED: $FAIL (pass=$PASS)"; exit 1; fi
