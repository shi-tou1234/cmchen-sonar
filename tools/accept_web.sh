#!/usr/bin/env bash
# 网页版验收（任务 2/3）：起服务 → 静态页断言 → API 逐条断言 → trash 探针。
# 全过末行打印 WEB ACCEPT PASS；任何一项失败 exit 1。
# 探针用 fixture 内临时目录（进回收站=原位消失，fixture 口径不破坏）。
set -u
cd "$(dirname "$0")/.."
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }

PROBE="tests/fixture_data/fixture/_accept_probe"
rm -rf "$PROBE" 2>/dev/null

# 1. 起服务（端口自动挑空闲；DS_NO_OPEN 防弹浏览器）
DS_NO_OPEN=1 ./build/cmchen-diskscope.exe --serve --port 0 > build/rt_serve.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
PORT=""
for i in $(seq 1 50); do
  PORT=$(grep -o "127.0.0.1:[0-9]*" build/rt_serve.log 2>/dev/null | head -1 | cut -d: -f2)
  [ -n "$PORT" ] && break
  sleep 0.2
done
if [ -n "$PORT" ]; then ok serve_up; else bad serve_up; echo "WEB ACCEPT FAILED"; exit 1; fi
B="http://127.0.0.1:$PORT"
TOKEN=$(grep -o "t=[0-9a-f]*" build/rt_serve.log | head -1 | cut -d= -f2)
if [ -n "$TOKEN" ]; then ok token_issued; else bad token_issued; echo "WEB ACCEPT FAILED"; exit 1; fi
AUTH="X-Ds-Token: $TOKEN"

# 2. 静态页：三灯关键词 / 四段人话渲染标记 / 三模式入口 / 明暗模式 / JS
IDX=$(curl -sf "$B/?t=$TOKEN")
if echo "$IDX" | grep -q "可自动清理" && echo "$IDX" | grep -q "需人工判断" && echo "$IDX" | grep -q "谨慎清理"; then
  ok html_three_lights; else bad html_three_lights; fi
if echo "$IDX" | grep -q 'data-field="what"' && echo "$IDX" | grep -q 'data-field="can_delete"' \
   && echo "$IDX" | grep -q 'data-field="consequence"' && echo "$IDX" | grep -q 'data-field="how"'; then
  ok html_four_fields; else bad html_four_fields; fi
if echo "$IDX" | grep -q 'data-mode="full"' && echo "$IDX" | grep -q 'data-mode="quick"' \
   && echo "$IDX" | grep -q 'data-mode="custom"'; then
  ok html_three_modes; else bad html_three_modes; fi
curl -sf -H "$AUTH" "$B/style.css" | grep -q "prefers-color-scheme" && ok html_dark_mode || bad html_dark_mode
curl -sf -H "$AUTH" "$B/app.js" | grep -q "api/report" && ok html_app_js || bad html_app_js

# 3. /api/disks：≥1 块盘且字段齐全
curl -sf -H "$AUTH" "$B/api/disks" -o build/rt_disks.json
python - <<'PYEOF' && ok disks_ok || bad disks_ok
import json
d = json.load(open("build/rt_disks.json", encoding="utf-8"))["disks"]
assert len(d) >= 1, d
for x in d:
    assert {"letter", "type", "total", "used", "free"} <= set(x), x
PYEOF

# 4. /api/plan：quick 排除 Windows（大小写不敏感）、full 全固定盘
curl -sf -H "$AUTH" "$B/api/plan?mode=quick" -o build/rt_plan_q.json
python - <<'PYEOF' && ok plan_api_quick || bad plan_api_quick
import json
p = json.load(open("build/rt_plan_q.json", encoding="utf-8"))
assert p["roots"] == ["C:\\"], p
assert any(e.lower().replace("/", "\\") == "c:\\windows\\" for e in p["excluded"]), p
PYEOF
curl -sf -H "$AUTH" "$B/api/plan?mode=full" -o build/rt_plan_f.json
python - <<'PYEOF' && ok plan_api_full || bad plan_api_full
import json
p = json.load(open("build/rt_plan_f.json", encoding="utf-8"))
assert len(p["roots"]) >= 1 and all(len(r) == 3 and r[1] == ":" for r in p["roots"]), p
PYEOF

# 5. 扫描 fixture → status 到 ready
curl -sf -H "$AUTH" -X POST "$B/api/scan" -d '{"mode":"custom","root":"tests/fixture_data/fixture"}' >/dev/null
READY=0
for i in $(seq 1 120); do
  PH=$(curl -sf -H "$AUTH" "$B/api/status" | python -c "import json,sys; print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && READY=1 && break
  [ "$PH" = "error" ] && break
  sleep 0.5
done
[ "$READY" = "1" ] && ok scan_ready || bad "scan_ready($PH)"

# 6. /api/report：topk≥1、总量>0、三灯都有项且四段人话全非空
curl -sf -H "$AUTH" "$B/api/report" -o build/rt_web_report.json
python - <<'PYEOF' && ok report_ok || bad report_ok
import json
r = json.load(open("build/rt_web_report.json", encoding="utf-8"))
assert len(r["top_files"]) >= 1 and len(r["top_dirs"]) >= 1, "topk"
assert r["stats"]["total_size"] > 0
assert "dup" in r and "groups" in r["dup"]
n = 0
for k in ("green", "yellow", "red"):
    assert r["tiers"][k]["items"], k
    for it in r["tiers"][k]["items"]:
        for f in ("what", "can_delete", "consequence", "how"):
            assert it[f].strip(), (k, f, it["label"])
        n += 1
assert n >= 3
PYEOF

# 7. trash 探针：临时拷贝 → 移回收站 → 原位消失；越权路径被拒
mkdir -p "$PROBE"
printf 'accept probe' > "$PROBE/probe.bin"
CODE=$(curl -s -H "$AUTH" -o build/rt_trash.json -w "%{http_code}" -X POST "$B/api/trash" -d "{\"path\":\"$PROBE/probe.bin\"}")
[ "$CODE" = "200" ] && ok trash_api_200 || bad "trash_api_200($CODE)"
[ ! -f "$PROBE/probe.bin" ] && ok trash_gone || bad trash_gone
CODE2=$(curl -s -H "$AUTH" -o /dev/null -w "%{http_code}" -X POST "$B/api/trash" -d '{"path":"README.md"}')
[ "$CODE2" = "400" ] && ok trash_outside_rejected || bad "trash_outside_rejected($CODE2)"
rm -rf "$PROBE" 2>/dev/null

# 8. /api/list 下钻：根与子目录
curl -sf -H "$AUTH" "$B/api/list?path=tests/fixture_data/fixture" -o build/rt_list_root.json
python - <<'PY2' && ok list_root || bad list_root
import json
d = json.load(open("build/rt_list_root.json", encoding="utf-8"))
assert d["parent"] == "" and d["total_children"] >= 1 and len(d["items"]) >= 1, d.get("total_children")
PY2
curl -sf -H "$AUTH" "$B/api/list?path=tests/fixture_data/fixture/dup" -o build/rt_list_dup.json
python - <<'PY2' && ok list_dup || bad list_dup
import json
d = json.load(open("build/rt_list_dup.json", encoding="utf-8"))
assert d["parent"] != "", d
files = [i for i in d["items"] if not i["dir"]]
assert len(files) >= 5, files
PY2

# 9. /api/recycle：至少一块盘，字段齐全
curl -sf -H "$AUTH" "$B/api/recycle" -o build/rt_recycle.json
python - <<'PY2' && ok recycle_ok || bad recycle_ok
import json
d = json.load(open("build/rt_recycle.json", encoding="utf-8"))
assert len(d["items"]) >= 1, d
for x in d["items"]:
    assert {"letter", "bytes", "count"} <= set(x), x
PY2

# 10. 跳过去重：skipDup=true 重扫后 dup.groups 必须为 0
curl -sf -H "$AUTH" -X POST "$B/api/scan" -d '{"mode":"custom","root":"tests/fixture_data/fixture","skipDup":true}' >/dev/null
READY2=0
for i in $(seq 1 60); do
  PH=$(curl -sf -H "$AUTH" "$B/api/status" | python -c "import json,sys; print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && READY2=1 && break
  sleep 0.5
done
[ "$READY2" = "1" ] && ok skipdup_ready || bad "skipdup_ready($PH)"
curl -sf -H "$AUTH" "$B/api/report" -o build/rt_skipdup.json
python - <<'PY2' && ok skip_dup_ok || bad skip_dup_ok
import json
r = json.load(open("build/rt_skipdup.json", encoding="utf-8"))
assert r["dup"]["groups"] == 0, r["dup"]
assert r["tiers"]["green"]["items"], "跳过去重不影响三灯"
PY2

# 11. 反向断言：无 token 的 API 请求必须 403（防恶意网页驱动删除接口）
NT=$(curl -s -o /dev/null -w "%{http_code}" "$B/api/status")
[ "$NT" = "403" ] && ok token_enforced || bad "token_enforced($NT)"

kill $SRV 2>/dev/null
echo
if [ "$FAIL" = "0" ]; then
  echo "WEB ACCEPT PASS ($PASS)"
else
  echo "WEB ACCEPT FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
