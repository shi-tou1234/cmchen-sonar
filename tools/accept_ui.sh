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
EDGE="/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"
[ -x "$EDGE" ] || EDGE="/c/Program Files/Microsoft/Edge/Application/msedge.exe"
if [ ! -x "$EDGE" ]; then echo "UI ACCEPT FAILED: 找不到 msedge"; exit 1; fi
CDP=9333
ROOT="build/uitest"
PROFILE="build/_edgeprofile"

taskkill //F //IM cmchen-sonar.exe >/dev/null 2>&1
sleep 1
rm -rf "$ROOT" "$PROFILE"
mkdir -p "$ROOT/proj/cache/temp/sub/tempx"
head -c 300000 /dev/urandom > "$ROOT/proj/cache/temp/big1.bin"
head -c 120000 /dev/urandom > "$ROOT/proj/cache/temp/big2.bin"
head -c  90000 /dev/urandom > "$ROOT/proj/cache/temp/sub/tempx/deep.bin"   # 嵌套：验证删父目录后子行联动
echo "probe" > "$ROOT/proj/cache/temp/note.txt"

DS_NO_OPEN=1 ./build/cmchen-sonar.exe --serve --port 0 --root "$ROOT" > build/_ui.log 2>&1 &
SRV=$!
# 收尾一定清：Edge 的用户数据目录有几十 MB，只清开头的话每跑一次就留一份
trap 'kill $SRV 2>/dev/null; rm -rf "$PROFILE"' EXIT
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
       | python -c "import json,sys;print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 0.5
done
[ "$PH" = "ready" ] || { echo "UI ACCEPT FAILED: 扫描没到 ready($PH)"; exit 1; }

"$EDGE" --headless=new --disable-gpu --remote-debugging-port=$CDP \
  --user-data-dir="$(cygpath -w "$PWD/$PROFILE")" about:blank >/dev/null 2>&1 &
sleep 3

python tools/uitest_cdp.py "$PORT" "$TOKEN" "$CDP"
RC=$?

echo "--- 磁盘复核 ---"
GONE=1
[ -d "$ROOT/proj/cache/temp" ] && GONE=0
[ "$GONE" = "1" ] && echo "temp 目录已消失 ✓" || echo "temp 目录还在 ✗"
taskkill //F //IM cmchen-sonar.exe >/dev/null 2>&1
if [ "$RC" = "0" ] && [ "$GONE" = "1" ]; then
  echo "UI ACCEPT PASS"
  exit 0
fi
echo "UI ACCEPT FAILED"
exit 1
