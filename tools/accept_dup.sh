#!/usr/bin/env bash
# 重复文件「整组只留一份」的真点验收：起服务（带重复的那份 fixture）→ headless Edge → CDP 点两下。
#
# 为什么单独一个脚本：界面验收用的 fixture（build/uitest，见 accept_ui.sh）里没有重复文件，
# 而带重复文件的那份 fixture 走的是 accept_web 的接口验收——"点两下按钮"这条路径两头都不覆盖，
# 所以给它一个自己的入口。断言：按钮拉栓 → 组里只剩 1 份 → 保留的那份没被动 → 磁盘上真少了 4 份。
set -u
cd "$(dirname "$0")/.."
EDGE="/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"
[ -x "$EDGE" ] || EDGE="/c/Program Files/Microsoft/Edge/Application/msedge.exe"
if [ ! -x "$EDGE" ]; then echo "DUP ACCEPT FAILED: 找不到 msedge"; exit 1; fi
CDP=9335
PROFILE="build/_edgeprofile_dup"
GRP="tests/fixture_data/fixture/dup"

taskkill //F //IM cmchen-sonar.exe >/dev/null 2>&1
sleep 1
python tools/make_fixture.py >/dev/null 2>&1   # 每次都从干净的 fixture 开始
rm -rf "$PROFILE"
BEFORE=$(ls "$GRP"/d*.bin 2>/dev/null | wc -l)

DS_NO_OPEN=1 ./build/cmchen-sonar.exe --serve --port 0 > build/_dup.log 2>&1 &
SRV=$!
# 收尾一定清：Edge 的用户数据目录有几十 MB，只清开头的话每跑一次就留一份
trap 'kill $SRV 2>/dev/null; rm -rf "$PROFILE"' EXIT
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
       | python -c "import json,sys;print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 0.5
done
[ "$PH" = "ready" ] || { echo "DUP ACCEPT FAILED: 扫描没到 ready($PH)"; exit 1; }

"$EDGE" --headless=new --disable-gpu --remote-debugging-port=$CDP \
  --user-data-dir="$(cygpath -w "$PWD/$PROFILE")" about:blank >/dev/null 2>&1 &
sleep 3

python tools/uitest_cdp.py "$PORT" "$TOKEN" "$CDP" --dup-check
RC=$?

AFTER=$(ls "$GRP"/d*.bin 2>/dev/null | wc -l)
python tools/make_fixture.py >/dev/null 2>&1   # 跑完把 fixture 复原：别让后面的验收看到一个"少了几份"的树
echo "--- 磁盘复核 ---"
echo "同内容的副本：原来 $BEFORE 份，现在 $AFTER 份"
taskkill //F //IM cmchen-sonar.exe >/dev/null 2>&1
if [ "$RC" = "0" ] && [ "$BEFORE" -gt 1 ] && [ "$AFTER" = "1" ]; then
  echo "DUP ACCEPT PASS"
  exit 0
fi
echo "DUP ACCEPT FAILED"
exit 1
