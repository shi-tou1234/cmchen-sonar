#!/usr/bin/env bash
# 重复文件「整组只留一份」的真点验收：起服务（带重复的那份 fixture）→ headless Edge → CDP 点两下。
#
# 为什么单独一个脚本：界面验收用的 fixture（build/uitest，见 accept_ui.sh）里没有重复文件，
# 而带重复文件的那份 fixture 走的是 accept_web 的接口验收——"点两下按钮"这条路径两头都不覆盖，
# 所以给它一个自己的入口。断言：按钮拉栓 → 组里只剩 1 份 → 保留的那份没被动 → 磁盘上真少了 4 份。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出：CI 的 Windows 控制台默认 cp1252，print 一遇中文直接抛异常，
# 会把"逻辑其实已经通过"的断言炸成 FAIL（首轮 CI 十几个红灯全是这么来的）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
# 浏览器三平台探测（同 accept_ui.sh）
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
if [ -z "$BROWSER" ] || [ ! -x "$BROWSER" ]; then echo "DUP ACCEPT FAILED: 找不到可用浏览器（Edge/Chrome/Chromium）"; exit 1; fi
if [ -n "$IS_WIN" ]; then EXE=./build/cmchen-sonar.exe; PY=python
else EXE=./build/cmchen-sonar; PY=$(command -v python3 || echo python3); fi
CDP=$($PY tools/pick_port.py 9335)   # 现找空闲口（同上：010-05 审查补）
PROFILE="build/_edgeprofile_dup"
GRP="tests/fixture_data/fixture/dup"

# 不按镜像名强杀全部实例（用户开着的窗口可能在跑删除作业）：先等自家上一轮退场，等不到就明说
for i in $(seq 1 20); do
  if [ -n "$IS_WIN" ]; then tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" || break
  else pgrep -x cmchen-sonar >/dev/null 2>&1 || break; fi
  sleep 0.5
done
if [ -n "$IS_WIN" ]; then
  tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" && { echo "DUP ACCEPT FAILED: 检测到正在运行的 cmchen-sonar.exe——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
else
  pgrep -x cmchen-sonar >/dev/null 2>&1 && { echo "DUP ACCEPT FAILED: 检测到正在运行的 cmchen-sonar 进程——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
fi
sleep 1
$PY tools/make_fixture.py >/dev/null 2>&1   # 每次都从干净的 fixture 开始
rm -rf "$PROFILE"
BEFORE=$(ls "$GRP"/d*.bin 2>/dev/null | wc -l | tr -d ' 	')

DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 "$EXE" --serve --port 0 > build/_dup.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
PORT=""
for i in $(seq 1 50); do
  PORT=$(grep -o "127.0.0.1:[0-9]*" build/_dup.log 2>/dev/null | head -1 | cut -d: -f2)
  [ -n "$PORT" ] && break
  sleep 0.2
done
[ -z "$PORT" ] && { echo "DUP ACCEPT FAILED: 服务没起来"; cat build/_dup.log; exit 1; }
TOKEN=$(grep -o "t=[0-9a-f]*" build/_dup.log | head -1 | cut -d= -f2)
curl -s -H "X-Ds-Token: $TOKEN" -X POST "http://127.0.0.1:$PORT/api/scan" \
  -d '{"mode":"custom","root":"tests/fixture_data/fixture"}' >/dev/null
PH=""
for i in $(seq 1 120); do
  PH=$(curl -s -H "X-Ds-Token: $TOKEN" "http://127.0.0.1:$PORT/api/status" \
       | $PY -c "import json,sys;print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 0.5
done
[ "$PH" = "ready" ] || { echo "DUP ACCEPT FAILED: 扫描没到 ready($PH)"; exit 1; }

if [ -n "$IS_WIN" ]; then UDD="$(cygpath -w "$PWD/$PROFILE")"; else UDD="$PWD/$PROFILE"; fi
"$BROWSER" --headless=new --disable-gpu --remote-debugging-port=$CDP \
  --user-data-dir="$UDD" about:blank >/dev/null 2>&1 &
sleep 3

$PY tools/uitest_cdp.py "$PORT" "$TOKEN" "$CDP" --dup-check
RC=$?

AFTER=$(ls "$GRP"/d*.bin 2>/dev/null | wc -l | tr -d ' 	')
$PY tools/make_fixture.py >/dev/null 2>&1   # 跑完把 fixture 复原：别让后面的验收看到一个"少了几份"的树
echo "--- 磁盘复核 ---"
echo "同内容的副本：原来 $BEFORE 份，现在 $AFTER 份"
if [ -n "$IS_WIN" ]; then kill $SRV 2>/dev/null; taskkill //F //PID "$SRV" >/dev/null 2>&1
else kill $SRV 2>/dev/null; fi
if [ "$RC" = "0" ] && [ "$BEFORE" -gt 1 ] && [ "$AFTER" = "1" ]; then
  echo "DUP ACCEPT PASS"
  exit 0
fi
echo "DUP ACCEPT FAILED"
exit 1
