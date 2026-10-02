#!/usr/bin/env bash
# 一次性跑完：起服务 → 起无头 Edge → 逐面板截图 → 收尾。
# 必须一条命令跑完：服务端有心跳守卫，浏览器一关它就 CLEANUP 退出。
set -u
cd "$(dirname "$0")/.."
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
EDGE="/c/Program Files (x86)/Microsoft/Edge/Application/msedge.exe"
[ -x "$EDGE" ] || EDGE="/c/Program Files/Microsoft/Edge/Application/msedge.exe"
CDP=9335
ROOT=build/_deckfit
PROFILE=build/_edgeprofile_deck
OUT=${1:-assets/deck_shots}

rm -rf "$ROOT" "$PROFILE"
mkdir -p "$ROOT"
cp -r tests/fixture_data/fixture/. "$ROOT/" 2>/dev/null

DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 ./build/cmchen-sonar.exe --serve --port 0 --root "$ROOT" > build/_deck_serve.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT

PORT=""
for i in $(seq 1 50); do
  PORT=$(grep -o "127.0.0.1:[0-9]*" build/_deck_serve.log 2>/dev/null | head -1 | cut -d: -f2)
  [ -n "$PORT" ] && break
  sleep 0.2
done
[ -z "$PORT" ] && { echo "服务没起来"; cat build/_deck_serve.log; exit 1; }
TOKEN=$(grep -o "t=[0-9a-f]*" build/_deck_serve.log | head -1 | cut -d= -f2)
echo "PORT=$PORT"

UDD="$(cygpath -w "$PWD/$PROFILE")"
"$EDGE" --headless=new --disable-gpu --remote-debugging-port=$CDP \
  --user-data-dir="$UDD" about:blank >/dev/null 2>&1 &
sleep 4

for i in $(seq 1 120); do
  PH=$(curl -s -H "X-Ds-Token: $TOKEN" "http://127.0.0.1:$PORT/api/status" \
       | python -c "import json,sys;print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 1
done
echo "phase=$PH"
[ "$PH" = "ready" ] || { echo "扫描没 ready"; exit 1; }

python tools/shot_deck.py "$PORT" "$TOKEN" "$CDP" "$OUT"
RC=$?
kill $SRV 2>/dev/null
exit $RC
