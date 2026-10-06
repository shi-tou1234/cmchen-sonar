#!/usr/bin/env bash
# 绿灯「一键清理」的真点验收：起服务（带绿灯样本的 fixture）→ headless Edge → CDP 点两下。
#
# 为什么单独一个脚本：单行删除按钮在 accept_ui.sh 里点过、重复文件整组在 accept_dup.sh
# 里点过，唯独"一键清完整档绿灯"这条批量路径两头都不覆盖——批量动作最怕"点了没反应"
# 或"一次点下去误删"，所以给它一个自己的入口。
# 断言：按钮拉栓 → 二次点击进入清理中 → 绿灯行标掉 → 回执弹出 → 磁盘上样本真少了。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出（同 accept_dup.sh：CI 的 Windows 控制台默认 cp1252）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
# 浏览器三平台探测（同 accept_ui.sh / accept_dup.sh）
case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) IS_WIN=1
    EDGE="/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"
    [ -x "$EDGE" ] || EDGE="/c/Program Files/Microsoft/Edge/Application/msedge.exe"
    BROWSER="$EDGE" ;;
  Darwin) IS_WIN=
    BROWSER="/Applications/Google Chrome.app/Contents/MacOS/Google Chrome" ;;
  *) IS_WIN=
    BROWSER=$(command -v google-chrome || command -v chromium || command -v chromium-browser || true) ;;
esac
if [ -z "$BROWSER" ] || [ ! -x "$BROWSER" ]; then echo "GREEN ACCEPT FAILED: 找不到可用浏览器（Edge/Chrome/Chromium）"; exit 1; fi
if [ -n "$IS_WIN" ]; then EXE=./build/cmchen-sonar.exe; PY=python
else EXE=./build/cmchen-sonar; PY=$(command -v python3 || echo python3); fi
CDP=$($PY tools/pick_port.py 9336)   # 现找空闲口（同上：2026-10-05 审查补）
PROFILE="build/_edgeprofile_green"
GRN="tests/fixture_data/fixture/green"

# 不按镜像名强杀全部实例（用户开着的窗口可能在跑删除作业）：先等自家上一轮退场，等不到就明说
for i in $(seq 1 20); do
  if [ -n "$IS_WIN" ]; then tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" || break
  else pgrep -x cmchen-sonar >/dev/null 2>&1 || break; fi
  sleep 0.5
done
if [ -n "$IS_WIN" ]; then
  tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" && { echo "GREEN ACCEPT FAILED: 检测到正在运行的 cmchen-sonar.exe——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
else
  pgrep -x cmchen-sonar >/dev/null 2>&1 && { echo "GREEN ACCEPT FAILED: 检测到正在运行的 cmchen-sonar 进程——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
fi
sleep 1
$PY tools/make_fixture.py >/dev/null 2>&1   # 每次都从干净的 fixture 开始
rm -rf "$PROFILE"
BEFORE=$(find "$GRN" -type f 2>/dev/null | wc -l | tr -d ' \t')
[ "$BEFORE" -lt 1 ] && { echo "GREEN ACCEPT FAILED: fixture 里没有绿灯样本（$GRN）"; exit 1; }

DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 "$EXE" --serve --port 0 > build/_green.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
PORT=""
for i in $(seq 1 50); do
  PORT=$(grep -o "127.0.0.1:[0-9]*" build/_green.log 2>/dev/null | head -1 | cut -d: -f2)
  [ -n "$PORT" ] && break
  sleep 0.2
done
[ -z "$PORT" ] && { echo "GREEN ACCEPT FAILED: 服务没起来"; cat build/_green.log; exit 1; }
TOKEN=$(grep -o "t=[0-9a-f]*" build/_green.log | head -1 | cut -d= -f2)
# 绿灯档不依赖重复文件：skipDup=true 少跑一段，专注界面这条路径
curl -s -H "X-Ds-Token: $TOKEN" -X POST "http://127.0.0.1:$PORT/api/scan" \
  -d '{"mode":"custom","root":"tests/fixture_data/fixture","skipDup":true}' >/dev/null
PH=""
for i in $(seq 1 120); do
  PH=$(curl -s -H "X-Ds-Token: $TOKEN" "http://127.0.0.1:$PORT/api/status" \
       | $PY -c "import json,sys;print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 0.5
done
[ "$PH" = "ready" ] || { echo "GREEN ACCEPT FAILED: 扫描没到 ready($PH)"; exit 1; }

if [ -n "$IS_WIN" ]; then UDD="$(cygpath -w "$PWD/$PROFILE")"; else UDD="$PWD/$PROFILE"; fi
"$BROWSER" --headless=new --disable-gpu --remote-debugging-port=$CDP \
  --user-data-dir="$UDD" about:blank >/dev/null 2>&1 &
sleep 3

$PY tools/uitest_cdp.py "$PORT" "$TOKEN" "$CDP" --green-check
RC=$?

AFTER=$(find "$GRN" -type f 2>/dev/null | wc -l | tr -d ' \t')
$PY tools/make_fixture.py >/dev/null 2>&1   # 跑完把 fixture 复原：别让后面的验收看到一个"被清空"的绿灯区
echo "--- 磁盘复核 ---"
echo "绿灯样本文件：原来 $BEFORE 个，现在 $AFTER 个"
if [ -n "$IS_WIN" ]; then kill $SRV 2>/dev/null; taskkill //F //PID "$SRV" >/dev/null 2>&1
else kill $SRV 2>/dev/null; fi
if [ "$RC" = "0" ] && [ "$BEFORE" -gt 0 ] && [ "$AFTER" -lt "$BEFORE" ]; then
  echo "GREEN_CREDITS=4"
  echo "GREEN ACCEPT PASS"
  exit 0
fi
echo "GREEN ACCEPT FAILED"
exit 1
