#!/usr/bin/env bash
# bench_report.sh —— "报告构建段"前后对比（2026-10-05 审查留档任务 E）。
#
# 为什么单独有它：tools/bench.sh 量的是 CLI 的扫描/去重路径，量不到 webserver 的
# **报告构建段**（emit_tiers 扫描全树判灯聚合 + Top-K + 树摘要）。而 2026-10-05 的
# 优化（增量前缀 DFS + 锚点哈希，取代"每文件 malloc 路径 + 锚点链表线性 strcmp"）
# 恰恰落在那一段。这里用同一棵"多锚点重灾树"（2000 个 node_modules 项目 × 30 文件）
# 走 HTTP 全流程计时：POST /api/scan → 轮询到 phase=ready（含扫描+去重+报告构建）。
#
# 用法：
#   bash tools/bench_report.sh <旧版exe> <新版exe>     # 两个路径都跑，出对比表
#   bash tools/bench_report.sh <exe>                   # 只跑一个（单边基线）
# 旧版怎么来：git worktree add build/_bench_head HEAD   然后在那棵树里 make（见本文件尾部注释）
set -u
cd "$(dirname "$0")/.."
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
PY=$(command -v python3 >/dev/null 2>&1 && echo python3 || echo python)
mkdir -p build

TREE=build/bench_report_tree
NPROJ=2000          # 2000 个项目，每个 node_modules/pkg 下 30 个 1KB 文件 = 6 万文件
ROUNDS=3

# ---------- 生成多锚点重灾树（幂等：已存在就复用） ----------
if [ ! -f "$TREE/.ready" ]; then
  rm -rf "$TREE"
  $PY - "$TREE" "$NPROJ" <<'PYEOF'
import os, sys
root, n = sys.argv[1], int(sys.argv[2])
for i in range(n):
    d = os.path.join(root, "proj%04d" % i, "node_modules", "pkg")
    os.makedirs(d, exist_ok=True)
    for j in range(30):
        with open(os.path.join(d, "f%02d.js" % j), "wb") as f:
            f.write(("// %d-%d " % (i, j)).encode() * 128)   # 每份 1KB
open(os.path.join(root, ".ready"), "w").close()
PYEOF
fi
FILES=$($PY -c "import os,sys;r='$TREE';print(sum(len(f) for _,_,f in os.walk(r)))")
echo "== 重灾树就绪：$TREE（$FILES 个文件，$NPROJ 个 node_modules 锚点）=="

ABS=$($PY -c "import os;print(os.path.abspath('$TREE').replace(chr(92), '/'))")

# ---------- 单边计时：起服务 → 每轮 POST /api/scan → 等到 ready，记墙钟 ----------
run_one() {
  local bin="$1" skip="$2" tag="$3"
  local log="build/_bench_serve.log"
  DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 DS_WEB_DEV=0 "$bin" --serve --port 0 > "$log" 2>&1 &
  local pid=$!
  local port="" token="" i
  for i in $(seq 1 60); do
    port=$(grep -o "127.0.0.1:[0-9]*" "$log" 2>/dev/null | head -1 | cut -d: -f2)
    [ -n "$port" ] && break
    sleep 0.2
  done
  token=$(grep -o "t=[0-9a-f]*" "$log" | head -1 | cut -d= -f2)
  if [ -z "$port" ] || [ -z "$token" ]; then echo "SERVE_FAIL $tag"; kill $pid 2>/dev/null; return 1; fi
  local B="http://127.0.0.1:$port" AUTH="X-Ds-Token: $token"
  local times=""
  local r
  for r in $(seq 1 $ROUNDS); do
    local t0 t1
    t0=$($PY -c "import time;print(time.time())")
    # 请求体先写成 UTF-8 文件再 --data-binary @file：**含中文的路径绝不能放命令行**——
    # MSYS 的 bash 会把中文参数转成 ANSI/GBK 交给原生 curl.exe（本机踩过），
    # 服务端收到乱码路径直接 error，且错误 JSON 里再带 GBK 字节让解析也失败。
    $PY -c "import json,sys;print(json.dumps({'mode':'custom','root':sys.argv[1],'skipDup':sys.argv[2]=='true'},ensure_ascii=False))" "$ABS" "$skip" > build/_bench_scan_body.json
    curl -s -H "$AUTH" -X POST "$B/api/scan" --data-binary @build/_bench_scan_body.json >/dev/null
    for i in $(seq 1 600); do
      local ph
      ph=$(curl -s -H "$AUTH" "$B/api/status" | $PY -c "import json,sys;print(json.load(sys.stdin).get('phase','')[:5])")
      [ "$ph" = "ready" ] && break
      [ "$ph" = "error" ] && { echo "SCAN_ERROR $tag"; break; }
      sleep 0.05
    done
    t1=$($PY -c "import time;print(time.time())")
    times="$times $($PY -c "print('%.0f' % (($t1 - $t0) * 1000))")"
  done
  kill $pid 2>/dev/null
  wait $pid 2>/dev/null
  echo "$times" | awk -v tag="$tag" '{ n=split($0,a," "); for(i=1;i<=n;i++) v[i]=a[i];
    for(i=1;i<n;i++) for(j=i+1;j<=n;j++) if(v[i]>v[j]){t=v[i];v[i]=v[j];v[j]=t}
    printf "%s 中位 %d ms（三趟 %s）\n", tag, v[int((n+1)/2)], $0 }'
}

echo
echo "== A. 整段（扫描 + 去重 + 报告构建） =="
if [ $# -ge 2 ]; then run_one "$1" false "旧版(HEAD)"; fi
run_one "$2" false "现版"

echo
echo "== B. 跳过去重（扫描 + 报告构建——报告段占比更大） =="
if [ $# -ge 2 ]; then run_one "$1" true "旧版(HEAD)"; fi
run_one "$2" true "现版"
echo
echo "（旧版构建方法：git worktree add build/_bench_head HEAD && cd build/_bench_head && mingw32-make cli）"
