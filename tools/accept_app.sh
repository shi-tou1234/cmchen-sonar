#!/usr/bin/env bash
# Windows-only：探针 app_probe.py 走 ctypes.windll，CDP 连 WebView2 调试口；
# macOS/Linux 不跑本脚本（run_tests.sh 有 IS_WIN 守卫，窗口冒烟在 ci.yml 另测）。
# 应用模式验收：不带参数启动（等同双击）→ 确认它开的是"本程序自己的窗口"而不是浏览器。
#
# 断言四件事：窗口类名是我们自己的 SonarApp、标题变成了页面标题（说明 WebView2 真把页面
# 加载并跑了 JS）、窗口里确实画出了界面（数颜色种类，纯白/纯黑就是没画出来）、黑窗已隐藏。
# 若这台机器没有 WebView2 内核，程序会按设计回退到"起服务 + 开浏览器"——那也算通过，
# 但要在输出里说清楚是回退，不能悄悄放过。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出：CI 的 Windows 控制台默认 cp1252，print 一遇中文直接抛异常，
# 会把"逻辑其实已经通过"的断言炸成 FAIL（首轮 CI 十几个红灯全是这么来的）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }

# 不替用户强杀所有同名实例（用户开着的窗口可能在跑删除作业）：等上一轮退场，等不到就明说
for i in $(seq 1 20); do
  tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" || break
  sleep 0.5
done
tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" && { echo "APP ACCEPT FAILED: 检测到正在运行的 cmchen-sonar.exe——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
sleep 1
rm -f build/_app.log
# 不带任何参数启动：这就是用户双击时走的路
./build/cmchen-sonar.exe > build/_app.log 2>&1 &
APP=$!
PID=""
for i in $(seq 1 40); do
  PID=$(python -c "
import subprocess
o = subprocess.run(['tasklist','/FI','IMAGENAME eq cmchen-sonar.exe','/FO','CSV'],capture_output=True).stdout.decode('mbcs','replace')
ls = [l.split(',')[1].strip('\"') for l in o.splitlines()[1:] if l.startswith('\"')]
print(ls[0] if ls else '')
")
  [ -n "$PID" ] && break
  sleep 0.3
done
[ -z "$PID" ] && { echo "APP ACCEPT FAILED: 进程没起来"; cat build/_app.log; exit 1; }
sleep 6      # 等 WebView2 初始化 + 页面加载

OUT=$(python tools/app_probe.py "$PID" --close --png build/app_shot.png 2>&1)
echo "$OUT"

if echo "$OUT" | grep -q '"app_window": true'; then
  ok app_window_up
  echo "$OUT" | grep -q '"title_ok": true' && ok app_title_from_page || bad app_title_from_page
  echo "$OUT" | grep -q '"painted": true' && ok app_ui_painted || bad app_ui_painted
  echo "$OUT" | grep -q '"console_visible": false' && ok console_hidden || bad console_hidden
  sleep 2
  # CI 虚拟机慢：关窗消息送达、进程退场都可能晚于本地好几秒——固定 sleep 后一锤定音
  # 在 runner 上等到过一次红灯。改成轮询：最多再等 15 秒，退干净了算过，等满还在才 FAIL。
  GONE=0
  for i in $(seq 1 50); do
    if ! kill -0 "$APP" 2>/dev/null; then GONE=1; break; fi
    sleep 0.3
  done
  if [ "$GONE" = "1" ]; then ok app_exits_on_close; else bad app_exits_on_close; fi
elif grep -q "APP_FALLBACK" build/_app.log; then
  ok app_window_up   # 这台机器没有 WebView2 内核：按设计回退到浏览器，不算失败
  echo "      （本机没有 WebView2 内核，已按设计回退到浏览器打开）"
  kill $APP 2>/dev/null
else
  bad app_window_up
fi

# 只收自己那份：$PID 是探到的本体进程号（进程退过就静默跳过）
[ -n "$PID" ] && taskkill //F //PID "$PID" >/dev/null 2>&1
kill $APP 2>/dev/null
# 如实报账给 run_tests.sh：满跑 5 项；本机没有 WebView2 内核走浏览器回退时只有
# app_window_up 那 1 项——回退机器不再冒领没跑过的 4 项（旧口径记死 5，同类假绿）。
echo "APPC_CREDITS=$PASS"
echo
if [ "$FAIL" = "0" ]; then echo "APP ACCEPT PASS ($PASS)"; else echo "APP ACCEPT FAILED: $FAIL (pass=$PASS)"; exit 1; fi
