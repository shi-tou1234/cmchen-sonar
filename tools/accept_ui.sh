#!/usr/bin/env bash
# 真实点击验收：起服务 → 造一个"可清理"的目录 → headless Edge 打开页面 →
# 用 CDP 真的点两下「移到回收站」→ 断言按钮拉栓、行被标掉、回执弹出、父子行联动、磁盘上真的没了。
#
# 为什么单独有这一条：curl 打接口只能证明后端对，证明不了"用户点按钮会发生什么"。
# 我们把"点了删除没反应"这类问题全都复现在前端（原生 confirm 被浏览器静音、内嵌资源分支
# 漏发 Set-Cookie 导致全站 403），两条都只有真点一次才会暴露。
# 全过打印 UI ACCEPT PASS；收尾用 CDP 的 Browser.close，不去 taskkill 整片 msedge。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出：CI 的 Windows 控制台默认 cp1252，print 一遇中文直接抛异常，
# 会把"逻辑其实已经通过"的断言炸成 FAIL（首轮 CI 十几个红灯全是这么来的）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
# 浏览器三平台探测：Windows=自带 Edge；macOS=Chrome.app；Linux=google-chrome/chromium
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
if [ -z "$BROWSER" ] || [ ! -x "$BROWSER" ]; then echo "UI ACCEPT FAILED: 找不到可用浏览器（Edge/Chrome/Chromium）"; exit 1; fi
if [ -n "$IS_WIN" ]; then EXE=./build/cmchen-sonar.exe; PY=python
else EXE=./build/cmchen-sonar; PY=$(command -v python3 || echo python3); fi
CDP=$($PY tools/pick_port.py 9333)   # 现找空闲口：僵尸浏览器占着固定口会造成'唯独真点击段超时'的幽灵红（2026-10-05 审查补）
ROOT="build/uitest"
PROFILE="build/_edgeprofile"

# 不按镜像名强杀全部实例（用户开着的窗口可能在跑删除作业）：先等自家上一轮退场，等不到就明说
for i in $(seq 1 20); do
  if [ -n "$IS_WIN" ]; then tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" || break
  else pgrep -x cmchen-sonar >/dev/null 2>&1 || break; fi
  sleep 0.5
done
if [ -n "$IS_WIN" ]; then
  tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe" && { echo "UI ACCEPT FAILED: 检测到正在运行的 cmchen-sonar.exe——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
else
  pgrep -x cmchen-sonar >/dev/null 2>&1 && { echo "UI ACCEPT FAILED: 检测到正在运行的 cmchen-sonar 进程——请先关掉它再跑（脚本不替用户强杀）"; exit 1; }
fi
sleep 1
rm -rf "$ROOT" "$PROFILE"
mkdir -p "$ROOT/proj/cache/temp/sub/temp"
head -c 300000 /dev/urandom > "$ROOT/proj/cache/temp/big1.bin"
head -c 120000 /dev/urandom > "$ROOT/proj/cache/temp/big2.bin"
head -c  90000 /dev/urandom > "$ROOT/proj/cache/temp/sub/temp/deep.bin"   # 嵌套：验证删父目录后子行联动
echo "probe" > "$ROOT/proj/cache/temp/note.txt"

DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 "$EXE" --serve --port 0 --root "$ROOT" > build/_ui.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
PORT=""
for i in $(seq 1 50); do
  PORT=$(grep -o "127.0.0.1:[0-9]*" build/_ui.log 2>/dev/null | head -1 | cut -d: -f2)
  [ -n "$PORT" ] && break
  sleep 0.2
done
[ -z "$PORT" ] && { echo "UI ACCEPT FAILED: 服务没起来"; cat build/_ui.log; exit 1; }
TOKEN=$(grep -o "t=[0-9a-f]*" build/_ui.log | head -1 | cut -d= -f2)
for i in $(seq 1 90); do
  PH=$(curl -s -H "X-Ds-Token: $TOKEN" "http://127.0.0.1:$PORT/api/status" \
       | $PY -c "import json,sys;print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 0.5
done
[ "$PH" = "ready" ] || { echo "UI ACCEPT FAILED: 扫描没到 ready($PH)"; exit 1; }

if [ -n "$IS_WIN" ]; then UDD="$(cygpath -w "$PWD/$PROFILE")"; else UDD="$PWD/$PROFILE"; fi
"$BROWSER" --headless=new --disable-gpu --remote-debugging-port=$CDP \
  --user-data-dir="$UDD" about:blank >/dev/null 2>&1 &
sleep 3

$PY tools/uitest_cdp.py "$PORT" "$TOKEN" "$CDP" > build/_ui_cdp.log 2>&1
RC=$?
cat build/_ui_cdp.log

echo "--- 磁盘复核 ---"
GONE=1
[ -d "$ROOT/proj/cache/temp" ] && GONE=0
[ "$GONE" = "1" ] && echo "temp 目录已消失 ✓" || echo "temp 目录还在 ✗"
if [ -n "$IS_WIN" ]; then kill $SRV 2>/dev/null; taskkill //F //PID "$SRV" >/dev/null 2>&1
else kill $SRV 2>/dev/null; fi
# 如实报账给 run_tests.sh：磁盘复核 1 项 + uitest 实报的叶子判据数（11）。
# 旧口径记死 13，和判据实际条数对不上；条数变了这里自动跟着走。
UA=$(grep -o "UITEST_ASSERTIONS=[0-9]*" build/_ui_cdp.log | tail -1 | cut -d= -f2)
if [ "$RC" = "0" ] && [ "$GONE" = "1" ]; then
  echo "UIC_CREDITS=$((1 + ${UA:-0}))"
  echo "UI ACCEPT PASS"
  exit 0
fi
echo "UI ACCEPT FAILED"
exit 1
