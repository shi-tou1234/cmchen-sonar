#!/usr/bin/env bash
# 网页版验收（任务 2/3）：起服务 → 静态页断言 → API 逐条断言 → trash 探针。
# 全过末行打印 WEB ACCEPT PASS；任何一项失败 exit 1。
# 探针用 fixture 内临时目录（进回收站=原位消失，fixture 口径不破坏）。
# 注意：界面走"内嵌资源优先"，服务端一律带 Content-Encoding: gzip，所以静态抓取都要 --compressed。
set -u
cd "$(dirname "$0")/.."
# 统一按 UTF-8 输出：CI 的 Windows 控制台默认 cp1252，print 一遇中文直接抛异常，
# 会把"逻辑其实已经通过"的断言炸成 FAIL（首轮 CI 十几个红灯全是这么来的）
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }
# 平台探测：IS_WIN=1 → Windows 套件（含独占锁探针/真点对话框等 Windows 专属断言）
case "$(uname -s 2>/dev/null)" in MINGW*|MSYS*|CYGWIN*) IS_WIN=1 ;; *) IS_WIN= ;; esac
PY=$(command -v python3 >/dev/null 2>&1 && echo python3 || echo python)
if [ -n "$IS_WIN" ]; then EXE=./build/cmchen-sonar.exe; ISOBIN=cmchen-sonar.exe
else EXE=./build/cmchen-sonar; ISOBIN=cmchen-sonar; fi

RBNAME='$Recycle.Bin'
RFNAME='$RABCDEF'
PROBE="tests/fixture_data/fixture/_accept_probe"
rm -rf "$PROBE" 2>/dev/null
# 第二个探针：验证"只清没被占用的文件"（整目录删不掉时的第二选择），扫描前就要存在
PROBE2="tests/fixture_data/fixture/_idle_probe"
rm -rf "$PROBE2"; mkdir -p "$PROBE2/sub"
printf 'idle-a' > "$PROBE2/a.bin"
printf 'idle-bb' > "$PROBE2/sub/b.bin"
# 第三个探针：永久删除的白名单（绿灯放行 / 非绿灯必须被拒），外加一个链接陷阱：
# pip/cache 里放一个 junction/符号链接指向隔壁 safe_target——递归永久删必须"只摘链接、绝不进目标"。
# 这曾经是个真 bug：链接在属性上就是"目录"，顺着递归就会把 safe_target 里的数据一起永久删掉。
# 说明（P1-5 收敛后）：绿灯的永久删除分两档——结构性模式（pip/cache 这类多段锚点）放行；
# 裸段名（temp / pip-cache 这类用户自己的工作目录也可能叫的名字）只许走回收站，
# 下面 7c3 专门钉这一条，所以本探针的绿灯用结构性写法。
PROBE3="tests/fixture_data/fixture/_purge_probe"
rm -rf "$PROBE3"; mkdir -p "$PROBE3/pip/cache" "$PROBE3/plain_dir" "$PROBE3/safe_target" "$PROBE3/temp"
printf 'purge-p' > "$PROBE3/pip/cache/a.tmp"
printf 'purge-q' > "$PROBE3/plain_dir/b.bin"
printf 'purge-r' > "$PROBE3/temp/t.tmp"
printf 'keep-me' > "$PROBE3/safe_target/keep.bin"
if [ -n "$IS_WIN" ]; then
  # 注意用 //J：单个 /J 会被 MSYS 当路径改写掉，mklink 收不到参数（踩过）
  cmd //c mklink //J "$(cygpath -w "$PROBE3/pip/cache/jlink")" "$(cygpath -w "$PROBE3/safe_target")" >/dev/null 2>&1
else
  # 相对符号链接以"链接所在目录"为基准：链接住在 pip/cache/ 里，目标是仓库探针根下的
  # safe_target——要往上跳两级。写成 ../safe_target 会指到不存在的 pip/safe_target
  # （Windows 分支用绝对路径所以本机一直是绿的；这两级是 CI 首跑 POSIX 才暴露的）。
  ln -s ../../safe_target "$PROBE3/pip/cache/jlink" 2>/dev/null
fi
[ -e "$PROBE3/pip/cache/jlink/keep.bin" ] && ok purge_probe_link_ready || bad purge_probe_link_ready
# 第四个探针：伪造一个回收站（里面放个名字带 Temp 的东西）。
# 这曾经是个真 bug：回收站里的内容被重新归类进"临时文件"绿灯，用户看到"删了重扫还在"。
# 第五个探针：名字里带 temp 但不是 temp 那一段（template）。
# 规则表存的是段名，匹配必须卡住段边界："temp" 不许命中 "template"，否则用户自己的
# template 目录会被误判成绿灯——而绿灯是唯一开放永久删除的一档。这里放一个专抓这条。
PROBE5="tests/fixture_data/fixture/_phantom_probe"
rm -rf "$PROBE5"; mkdir -p "$PROBE5/template"
printf 'phantom' > "$PROBE5/template/x.bin"
PROBE4="tests/fixture_data/fixture/_rb_probe"
rm -rf "$PROBE4"
if [ -n "$IS_WIN" ]; then
  mkdir -p "$PROBE4/\$Recycle.Bin/S-1-5-21-1-1/\$RABCDEF/Temp"
  printf 'rb' > "$PROBE4/\$Recycle.Bin/S-1-5-21-1-1/\$RABCDEF/Temp/x.tmp"
else
  # POSIX 版"回收站里的东西"：家目录式 .Trash 树（plan 逐根排除 + 规则表第二道保险）
  mkdir -p "$PROBE4/.Trash/Temp"
  printf 'rb' > "$PROBE4/.Trash/Temp/x.tmp"
fi

# 1. 起服务（端口自动挑空闲；DS_NO_OPEN 防弹浏览器）
DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 "$EXE" --serve --port 0 > build/rt_serve.log 2>&1 &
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

# 删除现在是后台作业：提交立刻回 202，结果走 /api/trash-status。
# 这条小函数等作业跑完并把最终 code 打到 stdout。
wait_job() {
  J=""
  for i in $(seq 1 160); do
    J=$(curl -s -H "$AUTH" "$B/api/trash-status" 2>/dev/null)
    B2=$(echo "$J" | $PY -c "import json,sys;print(json.load(sys.stdin)['busy'])" 2>/dev/null)
    [ "$B2" = "0" ] && break
    sleep 0.25
  done
  echo "$J" | $PY -c "import json,sys;print(json.load(sys.stdin).get('code',''))" 2>/dev/null
}

# 2. 静态页：三灯关键词 / 三段人话渲染标记 / 三模式入口 / 明暗模式 / JS
# 「怎么删」那段已收进「具体位置」标题行的动作胶囊（2026-10-01），不再单独一行，
# 所以这里盯三段 + 那个胶囊标记。
IDX=$(curl -sf --compressed "$B/?t=$TOKEN")
# 2b. 引导码一次性（P1-4）：上面那次 "/?t=" 导航成功后引导码即作废——裸 curl（不带 cookie）
#     再拿同一个 ?t= 进来必须吃 403，启动 URL 从此不再是长期活凭据。
#     （页面自己的后续请求靠那次响应种下的 HttpOnly cookie，不受影响。）
GP2=$(curl -s -o /dev/null -w "%{http_code}" "$B/?t=$TOKEN")
[ "$GP2" = "403" ] && ok bootstrap_spent_403 || bad "bootstrap_spent_403($GP2)"
if echo "$IDX" | grep -q "可自动清理" && echo "$IDX" | grep -q "需人工判断" && echo "$IDX" | grep -q "谨慎清理"; then
  ok html_three_lights; else bad html_three_lights; fi
if echo "$IDX" | grep -q 'data-field="what"' && echo "$IDX" | grep -q 'data-field="can_delete"' \
   && echo "$IDX" | grep -q 'data-field="consequence"' \
   && echo "$IDX" | grep -q 'class="sub-title2"' \
   && grep -q 'sub-title2-act' web/panels.js; then
  ok html_three_fields; else bad html_three_fields; fi
if echo "$IDX" | grep -q 'data-mode="full"' && echo "$IDX" | grep -q 'data-mode="quick"' \
   && echo "$IDX" | grep -q 'data-mode="custom"'; then
  ok html_three_modes; else bad html_three_modes; fi
curl -sf --compressed -H "$AUTH" "$B/style.css" | grep -q "prefers-color-scheme" && ok html_dark_mode || bad html_dark_mode
# 拆开后逐个确认五个前端脚本都真能取到（内容正确性交给 T10 指纹与真点验收）
SCRIPTS_OK=1
for f in app.js ui.js scan.js panels.js actions.js; do
  curl -sf --compressed -H "$AUTH" "$B/$f" -o /dev/null || SCRIPTS_OK=0
done
[ "$SCRIPTS_OK" = "1" ] && ok html_scripts || bad html_scripts
# 目录栏：每个导航项都必须有对应的栏目。指向空气的导航项 = "点了没反应"，静态就该抓到；
# 顺手禁止重复项（两项指向同一栏 = 高亮会跳错）
echo "$IDX" > build/rt_idx.html
$PY - <<'PYX' && ok nav_panels || bad nav_panels
import re
h = open("build/rt_idx.html", encoding="utf-8").read()
navs = re.findall(r'data-panel="([^"]+)"', h)
ids = set(re.findall(r'id="([^"]+)"', h))
assert 'id="nav"' in h and 'class="side"' in h, "目录栏容器没了"
assert len(navs) >= 7, "目录栏项数不对：%d（应为 7：00/LIVE/01-05；「跟上次比」v2.2.0 裁撤后从 8 减到 7）" % len(navs)
assert len(set(navs)) == len(navs), "有重复的导航项：%r" % navs
missing = [n for n in navs if n not in ids]
assert not missing, "导航项指向不存在的栏目：%r" % missing
panels = re.findall(r'class="[^"]*\bpanel\b[^"]*"[^>]*id="([^"]+)"', h) + \
         re.findall(r'id="([^"]+)"[^>]*class="[^"]*\bpanel\b[^"]*"', h)
# 按需面板不进目录栏是允许的（例如「文件夹浏览」是从空间地图/清单点进来的），
# 但必须真有代码能打开它——否则就是一个用户永远看不到的孤儿栏目。
ON_DEMAND = {"browser"}
orphan = [p for p in panels if p not in navs and p not in ON_DEMAND]
assert not orphan, "有栏目既不在目录栏、也不在按需名单里：%r" % orphan
js = "".join(open("web/" + f, encoding="utf-8").read()
             for f in ("app.js", "ui.js", "scan.js", "panels.js", "actions.js"))
for p in sorted(ON_DEMAND):
    probe1 = 'showPanel("%s"' % p
    probe2 = "showPanel('%s'" % p
    assert (probe1 in js) or (probe2 in js), "按需面板 %s 没有任何入口（showPanel 都找不到）" % p
print("  目录栏 %d 项，%d 个栏目一一对应" % (len(navs), len(panels)))
PYX

# 3. /api/disks：≥1 块盘且字段齐全
curl -sf -H "$AUTH" "$B/api/disks" -o build/rt_disks.json
$PY - <<'PYEOF' && ok disks_ok || bad disks_ok
import json
d = json.load(open("build/rt_disks.json", encoding="utf-8"))["disks"]
assert len(d) >= 1, d
for x in d:
    assert {"letter", "type", "total", "used", "free"} <= set(x), x
PYEOF

# 4. /api/plan：quick 根+系统排除、full 全固定卷——期望按平台给
curl -sf -H "$AUTH" "$B/api/plan?mode=quick" -o build/rt_plan_q.json
if [ -n "$IS_WIN" ]; then
$PY - <<'PYEOF' && ok plan_api_quick || bad plan_api_quick
import json
p = json.load(open("build/rt_plan_q.json", encoding="utf-8"))
assert p["roots"] == ["C:\\"], p
assert any(e.lower().replace("/", "\\") == "c:\\windows\\" for e in p["excluded"]), p
PYEOF
else
$PY - <<'PYEOF' && ok plan_api_quick || bad plan_api_quick
import json, sys
p = json.load(open("build/rt_plan_q.json", encoding="utf-8"))
assert p["roots"] == ["/"], p
mark = ("/System" if sys.platform == "darwin" else "/proc").lower()
ex = [e.lower().rstrip("/") for e in p["excluded"]]
assert mark in ex, (mark, p["excluded"])
# 家目录回收站必须全局排除（无论扫哪个根都不该把"删掉的"算回来）
home = (sys.platform == "darwin")  # 占位防误删注释
home = __import__("os").environ.get("HOME", "").lower().rstrip("/")
if home and home != "/":
    assert any(e.startswith(home + "/.trash") or e.startswith(home + "/.local/share/trash")
               for e in ex), p["excluded"]
PYEOF
fi
curl -sf -H "$AUTH" "$B/api/plan?mode=full" -o build/rt_plan_f.json
if [ -n "$IS_WIN" ]; then
$PY - <<'PYEOF' && ok plan_api_full || bad plan_api_full
import json
p = json.load(open("build/rt_plan_f.json", encoding="utf-8"))
assert len(p["roots"]) >= 1 and all(len(r) == 3 and r[1] == ":" for r in p["roots"]), p
PYEOF
else
$PY - <<'PYEOF' && ok plan_api_full || bad plan_api_full
import json, os
p = json.load(open("build/rt_plan_f.json", encoding="utf-8"))
assert len(p["roots"]) >= 1, p
for x in p["roots"]:
    assert x.startswith("/") and os.path.isdir(x.rstrip("/") or "/"), x
PYEOF
fi
if [ -n "$IS_WIN" ]; then
$PY - <<'PYEOF' && ok plan_skips_recycle || bad plan_skips_recycle
import json
# 每个扫描根底下都必须跳过回收站：否则用户会把"已经删掉的东西"重新看一遍
for f in ("build/rt_plan_q.json", "build/rt_plan_f.json"):
    p = json.load(open(f, encoding="utf-8"))
    ex = [e.lower().replace("/", chr(92)) for e in p["excluded"]]
    for r in p["roots"]:
        root = r if r.endswith(chr(92)) else r + chr(92)
        assert (root + "$recycle.bin" + chr(92)).lower() in ex, (f, r, p["excluded"])
PYEOF
else
$PY - <<'PYEOF' && ok plan_skips_recycle || bad plan_skips_recycle
import json
# POSIX：每个根下都排除 .Trash / .local/share/Trash（站点回收站）
for f in ("build/rt_plan_q.json", "build/rt_plan_f.json"):
    p = json.load(open(f, encoding="utf-8"))
    ex = [e.lower().rstrip("/") for e in p["excluded"]]
    for r in p["roots"]:
        base = r.lower().rstrip("/")          # mac 的根自带大写段（/System/...），比对前统一小写
        want = (base + "/.trash").rstrip("/")
        assert want in ex, (f, r, want, p["excluded"])
PYEOF
fi

# 5. 扫描 fixture → status 到 ready
curl -sf -H "$AUTH" -X POST "$B/api/scan" -d '{"mode":"custom","root":"tests/fixture_data/fixture"}' >/dev/null
READY=0
for i in $(seq 1 120); do
  PH=$(curl -sf -H "$AUTH" "$B/api/status" | $PY -c "import json,sys; print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && READY=1 && break
  [ "$PH" = "error" ] && break
  sleep 0.5
done
[ "$READY" = "1" ] && ok scan_ready || bad "scan_ready($PH)"

# 6. /api/report：topk≥1、总量>0、三灯都有项且四段人话全非空
curl -sf -H "$AUTH" "$B/api/report" -o build/rt_web_report.json
$PY - <<'PYEOF' && ok report_ok || bad report_ok
import json
r = json.load(open("build/rt_web_report.json", encoding="utf-8"))
assert len(r["top_files"]) >= 1 and len(r["top_dirs"]) >= 1, "topk"
assert r["stats"]["total_size"] > 0
assert "dup" in r and "groups" in r["dup"]
n = 0
for k in ("green", "yellow", "red"):
    assert r["tiers"][k]["items"], k
    for it in r["tiers"][k]["items"]:
        # 单处类别的 what 现在只留规则表底稿（路径/大小交给「具体位置」列表，
        # 不再重复一遍）——所以底稿非空即可，不能再要求它含路径。
        for f in ("what", "can_delete", "consequence", "how"):
            assert it[f].strip(), (k, f, it["label"])
        n += 1
assert n >= 3
PYEOF

# 6b. 云文件跳过计数：报告与状态各带一份 dup_offline（去重跳过云占位符的如实留痕，
#     fixture 没有云文件所以恒为 0——字段在不在就是这条断言盯的）。
curl -sf -H "$AUTH" "$B/api/status" -o build/rt_web_status.json
$PY - <<'PYEOF' && ok dup_offline_field || bad dup_offline_field
import json
r = json.load(open("build/rt_web_report.json", encoding="utf-8"))
s = json.load(open("build/rt_web_status.json", encoding="utf-8"))
assert isinstance(r.get("dup_offline"), int), "报告缺 dup_offline"
assert isinstance(s.get("dup_offline"), int), "状态缺 dup_offline"
assert r["dup_offline"] == 0, ("fixture 无云文件，应为 0", r["dup_offline"])
PYEOF

# 7e. 三灯里每个"位置"都必须真实存在，而且必须能下钻。
#     这是"幽灵路径"那一类 bug 的总闸门（子串命中被切到段中间 → .../temp 这种不存在的路径）。
$PY - "$B" "$TOKEN" <<'PY2' && ok tier_paths_all_real || bad tier_paths_all_real
import json, os, sys, urllib.parse, urllib.request
B, TOK = sys.argv[1], sys.argv[2]
r = json.load(open("build/rt_web_report.json", encoding="utf-8"))
paths = [s["path"] for k in ("green", "yellow", "red")
         for it in r["tiers"][k]["items"] for s in it.get("top", [])]
assert paths, "三灯里没有任何位置"
# ① 磁盘上必须真的存在（子串命中被切到段中间就会切出不存在的路径）
bad = [p for p in paths if not os.path.exists(p.replace("/", os.sep))]
assert not bad, "磁盘上不存在的位置: %r" % bad[:5]
# ② 必须能下钻（用户点它会走到 /api/list；不存在就会"下拉失败"）
fail = []
for p in paths:
    url = B + "/api/list?path=" + urllib.parse.quote(p)
    try:
        req = urllib.request.Request(url, headers={"X-Ds-Token": TOK})
        with urllib.request.urlopen(req) as x:
            if x.status != 200: fail.append((p, x.status))
    except Exception as e:
        fail.append((p, str(e)[:40]))
assert not fail, "下钻失败的位置: %r" % fail[:5]
print("  %d 个位置：存在 + 可下钻" % len(paths))
PY2
# 7f. 陷阱：名字里带 temp 但不是 temp 那一段（.../template）绝不许被误判进灯。
#     规则按"整个路径段"匹配：既不许把锚点切成不存在的 .../temp（段中间），
#     也不许让 template 这类目录混进绿灯——绿灯是唯一开放永久删除的一档。
$PY - <<'PY2' && ok no_substring_misjudge || bad no_substring_misjudge
import json
r = json.load(open("build/rt_web_report.json", encoding="utf-8"))
paths = [s["path"] for k in ("green", "yellow", "red")
         for it in r["tiers"][k]["items"] for s in it.get("top", [])]
assert not [p for p in paths if p.endswith("/_phantom_probe/temp")], "锚点被切成了不存在的 .../temp"
assert not [p for p in paths if "_phantom_probe" in p], \
    "template 被误判进灯了（子串匹配没卡段边界）: %r" % [p for p in paths if "_phantom_probe" in p]
print("  template 未被误判进任何一档")
PY2

# 7. trash 探针：临时拷贝 → 移回收站 → 原位消失；越权路径被拒
mkdir -p "$PROBE"
printf 'accept probe' > "$PROBE/probe.bin"
CODE=$(curl -s -H "$AUTH" -o build/rt_trash.json -w "%{http_code}" -X POST "$B/api/trash" -d "{\"path\":\"$PROBE/probe.bin\"}")
[ "$CODE" = "202" ] && ok trash_api_202 || bad "trash_api_202($CODE)"
JC=$(wait_job)
[ "$JC" = "ok" ] && ok trash_job_ok || bad "trash_job_ok($JC)"
[ ! -f "$PROBE/probe.bin" ] && ok trash_gone || bad trash_gone
CODE2=$(curl -s -H "$AUTH" -o /dev/null -w "%{http_code}" -X POST "$B/api/trash" -d '{"path":"README.md"}')
[ "$CODE2" = "400" ] && ok trash_outside_rejected || bad "trash_outside_rejected($CODE2)"
rm -rf "$PROBE" 2>/dev/null

# 7a 是 Windows 专属：独占锁（share=0）+ Restart Manager 指名占用进程。
# POSIX 上 unlink 不怕文件被打开着，busy 场景天然不成立——没有可比断言，跳过。
if [ -n "$IS_WIN" ]; then
# 7a. 占用者指名道姓：拿独占锁锁住一个文件再删 → 必须报 busy，且 holders 里要写出是谁占着
#     （Windows Restart Manager 只读查询，绝不结束任何进程；查不到就退化成原来那句"被别的程序占用"）
HOLDDIR="tests/fixture_data/fixture/_holder_probe"
mkdir -p "$HOLDDIR"
printf 'holder probe' > "$HOLDDIR/locked.bin"
$PY - "$PORT" "$TOKEN" "$HOLDDIR/locked.bin" <<'PYX' && ok holder_named || bad holder_named
import ctypes, ctypes.wintypes as w, json, os, sys, time, urllib.request
port, token, rel = sys.argv[1], sys.argv[2], sys.argv[3]
k = ctypes.WinDLL("kernel32", use_last_error=True)
k.CreateFileW.restype = ctypes.c_void_p
k.CreateFileW.argtypes = [w.LPCWSTR, w.DWORD, w.DWORD, ctypes.c_void_p, w.DWORD, w.DWORD, ctypes.c_void_p]
h = k.CreateFileW(os.path.abspath(rel), 0x80000000 | 0x40000000, 0, None, 3, 0x80, None)  # share=0 → 独占
assert h and h != -1, "没能锁住探针文件"
def call(path, data=None):
    hdr = {"X-Ds-Token": token}
    if data is not None: hdr["Content-Type"] = "application/json"
    req = urllib.request.Request("http://127.0.0.1:%s%s" % (port, path),
        data=json.dumps(data).encode() if data is not None else None, headers=hdr)
    return json.loads(urllib.request.urlopen(req, timeout=60).read().decode())
call("/api/trash", {"path": rel})
st = {}
for _ in range(40):
    time.sleep(0.4)
    st = call("/api/trash-status")
    if not st.get("busy"): break
k.CloseHandle(ctypes.c_void_p(h))
assert st.get("code") == "busy", "被独占锁住应报 busy，实际 %r" % st.get("code")
assert st.get("holders"), "没报出是谁占着它：%r" % st
assert any("python" in x.lower() for x in st["holders"]), "占用者里没有 python：%r" % st["holders"]
print("  占着它的是 %s（code=%s）" % ("、".join(st["holders"]), st["code"]))
PYX
rm -rf "$HOLDDIR" 2>/dev/null
fi

IDLECODE=$(curl -s -H "$AUTH" -o /dev/null -w "%{http_code}" -X POST "$B/api/trash-idle" -d "{\"path\":\"$PROBE2\"}")
[ "$IDLECODE" = "202" ] && ok idle_api_202 || bad "idle_api_202($IDLECODE)"
IC=$(wait_job)
[ "$IC" = "ok" ] && ok idle_job_ok || bad "idle_job_ok($IC)"
curl -s -H "$AUTH" "$B/api/trash-status" -o build/rt_idle.json
$PY - <<'PY2' && ok idle_moved_all || bad idle_moved_all
import json
d = json.load(open("build/rt_idle.json", encoding="utf-8"))
assert d["moved"] >= 2 and d["bytes"] > 0, d
PY2
[ ! -f "$PROBE2/a.bin" ] && [ ! -f "$PROBE2/sub/b.bin" ] && ok idle_files_gone || bad idle_files_gone
rm -rf "$PROBE2" 2>/dev/null

# 7c. 永久删除：唯一不进回收站的动作，只在绿灯上开放（白名单在服务端算，不靠前端藏按钮）
PG=$(curl -s -o build/rt_purge_bad.json -w "%{http_code}" -H "$AUTH" -X POST "$B/api/purge" -d "{\"path\":\"$PROBE3/plain_dir\"}")
[ "$PG" = "403" ] && ok purge_non_green_refused || bad "purge_non_green_refused($PG)"
[ -f "$PROBE3/plain_dir/b.bin" ] && ok purge_non_green_intact || bad purge_non_green_intact
# 7c3. P1-5 收敛：裸段名绿灯（用户自己的工作目录也叫 temp/pip-cache 这类名字）不再开放
#      永久删除——判绿照旧（界面口径不变），但不可恢复的那条路只留给结构性锚点；此处必须 403。
PB=$(curl -s -o /dev/null -w "%{http_code}" -H "$AUTH" -X POST "$B/api/purge" -d "{\"path\":\"$PROBE3/temp\"}")
[ "$PB" = "403" ] && ok purge_bare_green_refused || bad "purge_bare_green_refused($PB)"
[ -f "$PROBE3/temp/t.tmp" ] && ok purge_bare_green_intact || bad purge_bare_green_intact
P2=$(curl -s -o /dev/null -w "%{http_code}" -H "$AUTH" -X POST "$B/api/purge" -d "{\"path\":\"$PROBE3/pip/cache\"}")
[ "$P2" = "202" ] && ok purge_green_202 || bad "purge_green_202($P2)"
PC=$(wait_job)
[ "$PC" = "ok" ] && ok purge_green_ok || bad "purge_green_ok($PC)"
[ ! -f "$PROBE3/pip/cache/a.tmp" ] && ok purge_files_gone || bad purge_files_gone
# 链接必须"只摘自己"：目标目录里的 keep.bin 一根毫毛都不能少，链接本身要消失
[ -f "$PROBE3/safe_target/keep.bin" ] && ok purge_link_not_followed || bad purge_link_not_followed
[ ! -e "$PROBE3/pip/cache/jlink" ] && ok purge_link_gone || bad purge_link_gone
rm -rf "$PROBE3" 2>/dev/null

# 7c2. 删除授权必须解析 junction/符号链接（P0-7，2026-10-05 审查）：在扫描范围内放一个
#      指向扫描范围之外的 junction，经它访问的文件必须被 400 拒掉——词法前缀看不见
#      链接背后的真实位置；不做真实路径解析时这条会 202 通过并让 shell 对目标动手。
LINK_TARGET="build/rt_link_target"
rm -rf "$LINK_TARGET"; mkdir -p "$LINK_TARGET"
printf 'outside-root' > "$LINK_TARGET/outside.bin"
PROBE6="tests/fixture_data/fixture/_link_probe"
rm -rf "$PROBE6"; mkdir -p "$PROBE6"
if [ -n "$IS_WIN" ]; then
  # //J：单个 /J 会被 MSYS 当路径改写（同 7c 的注释）
  cmd //c mklink //J "$(cygpath -w "$PROBE6/jout")" "$(cygpath -w "$LINK_TARGET")" >/dev/null 2>&1
else
  ln -s "$(pwd)/$LINK_TARGET" "$PROBE6/jout" 2>/dev/null
fi
if [ -e "$PROBE6/jout/outside.bin" ]; then
  LK=$(curl -s -o build/rt_link_bypass.json -w "%{http_code}" -H "$AUTH" -X POST "$B/api/trash" \
       -d "{\"path\":\"$PROBE6/jout/outside.bin\"}")
  [ "$LK" = "400" ] && ok trash_junction_bypass_refused || bad "trash_junction_bypass_refused($LK)"
  [ -f "$LINK_TARGET/outside.bin" ] && ok trash_junction_target_intact || bad trash_junction_target_intact
else
  bad trash_junction_probe_ready
fi
rm -rf "$PROBE6" "$LINK_TARGET" 2>/dev/null

# 7d. 回收站里的内容不许再被归类成"可清理"（否则就是"删了重扫还在"那个 bug）
if [ -n "$IS_WIN" ]; then RC_NEEDLE='$recycle.bin'; else RC_NEEDLE='.trash'; fi
$PY - "$RC_NEEDLE" <<'PY2' && ok recycle_not_classified || bad recycle_not_classified
import json, sys
needle = sys.argv[1].lower()
r = json.load(open("build/rt_web_report.json", encoding="utf-8"))
n = 0
for k in ("green", "yellow", "red"):
    for it in r["tiers"][k]["items"]:
        for sub in it.get("top", []):
            assert needle not in sub["path"].lower(), sub["path"]
            n += 1
print("  检查了 %d 个位置（needle=%s）" % (n, needle))
PY2

# 8. /api/list 下钻：根与子目录
curl -sf -H "$AUTH" "$B/api/list?path=tests/fixture_data/fixture" -o build/rt_list_root.json
$PY - <<'PY2' && ok list_root || bad list_root
import json
d = json.load(open("build/rt_list_root.json", encoding="utf-8"))
assert d["parent"] == "" and d["total_children"] >= 1 and len(d["items"]) >= 1, d.get("total_children")
PY2
curl -sf -H "$AUTH" "$B/api/list?path=tests/fixture_data/fixture/dup" -o build/rt_list_dup.json
$PY - <<'PY2' && ok list_dup || bad list_dup
import json
d = json.load(open("build/rt_list_dup.json", encoding="utf-8"))
assert d["parent"] != "", d
files = [i for i in d["items"] if not i["dir"]]
assert len(files) >= 5, files
PY2

# 9. /api/recycle：至少一块盘，字段齐全
curl -sf -H "$AUTH" "$B/api/recycle" -o build/rt_recycle.json
$PY - <<'PY2' && ok recycle_ok || bad recycle_ok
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
  PH=$(curl -sf -H "$AUTH" "$B/api/status" | $PY -c "import json,sys; print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && READY2=1 && break
  sleep 0.5
done
[ "$READY2" = "1" ] && ok skipdup_ready || bad "skipdup_ready($PH)"
curl -sf -H "$AUTH" "$B/api/report" -o build/rt_skipdup.json
$PY - <<'PY2' && ok skip_dup_ok || bad skip_dup_ok
import json
r = json.load(open("build/rt_skipdup.json", encoding="utf-8"))
assert r["dup"]["groups"] == 0, r["dup"]
assert r["tiers"]["green"]["items"], "跳过去重不影响三灯"
PY2

# 11. 反向断言：无 token 的 API 请求必须 403（防恶意网页驱动删除接口）
NT=$(curl -s -o /dev/null -w "%{http_code}" "$B/api/status")
[ "$NT" = "403" ] && ok token_enforced || bad "token_enforced($NT)"

# 11b. 静态资源同样要令牌：没令牌连 favicon 都拿不到
NH=$(curl -s -o /dev/null -w "%{http_code}" "$B/favicon.png")
[ "$NH" = "403" ] && ok static_token_enforced || bad "static_token_enforced($NH)"

# 11c. Host 白名单：外部域名解析到 127.0.0.1（DNS 重绑定）也带不进令牌
HD=$(curl -s -o /dev/null -w "%{http_code}" -H "$AUTH" -H "Host: evil.example.com" "$B/api/status")
[ "$HD" = "403" ] && ok host_rebinding_blocked || bad "host_rebinding_blocked($HD)"

# 11d. 安全响应头齐全（防嗅探/防嵌套/防外链引用）
curl -s -D build/rt_headers.txt -o /dev/null -H "$AUTH" "$B/index.html"
grep -qi "X-Content-Type-Options: nosniff" build/rt_headers.txt \
  && grep -qi "X-Frame-Options: DENY" build/rt_headers.txt \
  && grep -qi "Content-Security-Policy: default-src 'none'" build/rt_headers.txt \
  && ok security_headers || bad security_headers

# 11e. 新图标就位（favicon 与页眉标各来一份）
curl -sf --compressed -H "$AUTH" "$B/favicon.png" -o build/rt_favicon.png
curl -sf --compressed -H "$AUTH" "$B/brand.png" -o build/rt_brand.png
$PY - <<'PY2' && ok icons_served || bad icons_served
for f in ("build/rt_favicon.png", "build/rt_brand.png"):
    d = open(f, "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n", f
PY2

# 11f. 折叠卡提示字段：每张类别卡都要有"点开…"的胶囊文案（老版本只有一个 ▸，用户不知道能展开）
$PY - <<'PY2' && ok tier_hint_markup || bad tier_hint_markup
h = open("web/index.html", encoding="utf-8").read()
assert 'data-field="hint"' in h and 'class="t-chev"' in h, "折叠提示标记缺失"
PY2

# 11g. 删除分级：已经不存在的路径回 410/gone（不是 500 报错，前端据此说"这条不用再删了"）
GP=$(curl -s -o /dev/null -w "%{http_code}" -H "$AUTH" -X POST "$B/api/trash" \
     -d '{"path":"tests/fixture_data/fixture/__no_such_file_xyz.bin"}')
[ "$GP" = "202" ] && ok trash_gone_202 || bad "trash_gone_202($GP)"
GC=$(wait_job)
[ "$GC" = "gone" ] && ok trash_gone_code || bad "trash_gone_code($GC)"

# 11h. 盘根拒绝：删"整个 D:" 这种事必须被挡下（清理工具不该有这种权限）
# 盘根在"是否落在扫描范围内"这一关就被挡下（400），根本轮不到提交作业——这正是想要的效果
if [ -n "$IS_WIN" ]; then DRPATH="D:/"; else DRPATH="/"; fi
DR=$(curl -s -o /dev/null -w "%{http_code}" -H "$AUTH" -X POST "$B/api/trash" -d "{\"path\":\"$DRPATH\"}")
[ "$DR" = "400" ] && ok trash_drive_root_refused || bad "trash_drive_root_refused($DR)"

# 11h2. 畸形 Content-Length（超大/负数/截断/重复）：手写 HTTP body 解析器的负向判据。
#       每种都必须 4xx 收场，绝不许把未初始化的堆尾巴当 JSON 解析、更不许提交删除作业。
$PY - "$PORT" "$TOKEN" <<'PY2' && ok body_cl_malformed_blocked || bad body_cl_malformed_blocked
import socket, sys
port, tok = int(sys.argv[1]), sys.argv[2]
H = ("Host: 127.0.0.1\r\nX-Ds-Token: %s\r\n" % tok).encode()
cases = [
    # ① 超大：超过 MAX_BODY(1MB)
    b"POST /api/trash HTTP/1.1\r\n" + H + b"Content-Length: 999999999999\r\n\r\n",
    # ② 负数：strtoull 会回绕成巨值，必须按超大处理
    b"POST /api/trash HTTP/1.1\r\n" + H + b"Content-Length: -5\r\n\r\n",
    # ③ 截断：声明 20 字节只发 14 再半关闭 → 短读必须被拒（不能解析残体）
    b"POST /api/trash HTTP/1.1\r\n" + H + b"Content-Length: 20\r\n\r\n" + b'{"path":"short"',
    # ④ 重复头：取首个 8，body 恰 8 字节——语义上必须走"缺 path"的拒绝路径
    b"POST /api/trash HTTP/1.1\r\n" + H
    + b"Content-Length: 8\r\nContent-Length: 999999999999\r\n\r\n" + b'{"a":123}',
]
for i, req in enumerate(cases):
    s = socket.create_connection(("127.0.0.1", port), timeout=8)
    s.sendall(req)
    if i == 2:
        s.shutdown(socket.SHUT_WR)   # 半关闭：让服务端的短读立即返回，不白等 IO 超时
    resp = b""
    try:
        while len(resp) < 64:
            chunk = s.recv(256)
            if not chunk:
                break
            resp += chunk
    except socket.timeout:
        pass
    s.close()
    text = resp.decode("latin-1", "replace")
    assert text.startswith("HTTP/1.1 4"), (i, text[:100])          # 400/403，绝不是 200/202
    assert '"started"' not in text, (i, text[:120])                 # 更不许真的提交作业
PY2

# 11i. 单 exe 分发路径：把 exe 放进没有 web/ 的目录里跑，界面只能来自"解密出来的内嵌资源"，
#      且解出来的字节必须和 web/ 源文件一模一样（加解密往返的端到端验证）
ISO=build/isolated
mkdir -p "$ISO"
cp -f "$EXE" "$ISO/"
rm -f "$ISO/iso.log"
# 注意：这里不能写成 `exec env ...` —— 子 shell 里 exec 换进程在 Git Bash 下起不来（实测空日志）。
# 代价是 $! 拿到的是外壳 PID，所以收尾按端口找真身杀（netstat → PID → taskkill）。
if [ -n "$IS_WIN" ]; then
  ( cd "$ISO" && DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 ./"$ISOBIN" --serve --port 0 > iso.log 2>&1 ) &
else
  # POSIX：exec 让子 shell 变成本体，收尾 kill $ISRV 就是杀服务（Git Bash 下 exec+env 有过坑，只在 POSIX 用）
  ( cd "$ISO" && exec env DS_NO_OPEN=1 DS_SERVE_PRINT_TOKEN=1 ./"$ISOBIN" --serve --port 0 > iso.log 2>&1 ) &
fi
ISRV=$!
IPORT=""
for i in $(seq 1 50); do
  IPORT=$(grep -o "127.0.0.1:[0-9]*" "$ISO/iso.log" 2>/dev/null | head -1 | cut -d: -f2)
  [ -n "$IPORT" ] && break
  sleep 0.2
done
ITOK=$(grep -o "t=[0-9a-f]*" "$ISO/iso.log" 2>/dev/null | head -1 | cut -d= -f2)
if [ -n "$IPORT" ] && [ -n "$ITOK" ]; then
  IB="http://127.0.0.1:$IPORT"
  IAUTH="X-Ds-Token: $ITOK"
  curl -sf --compressed -H "$IAUTH" "$IB/index.html" -o build/rt_iso_index.html \
    && cmp -s build/rt_iso_index.html web/index.html && ok iso_index_roundtrip || bad iso_index_roundtrip
  curl -sf --compressed -H "$IAUTH" "$IB/style.css" -o build/rt_iso_style.css \
    && cmp -s build/rt_iso_style.css web/style.css && ok iso_style_roundtrip || bad iso_style_roundtrip
  curl -sf --compressed -H "$IAUTH" "$IB/app.js" -o build/rt_iso_app.js \
    && cmp -s build/rt_iso_app.js web/app.js && ok iso_app_roundtrip || bad iso_app_roundtrip
  # pure.js 也必须是"盘上源码 == 跑起来那份"：它是纯函数层（速率/剩余时间/导出排版），
  # 漏对比曾让"exe 里的 pure.js 与源码不一致"没有判据会红（审计发现）。
  curl -sf --compressed -H "$IAUTH" "$IB/pure.js" -o build/rt_iso_pure.js \
    && cmp -s build/rt_iso_pure.js web/pure.js && ok iso_pure_roundtrip || bad iso_pure_roundtrip
  curl -sf --compressed -H "$IAUTH" "$IB/brand.png" -o build/rt_iso_brand.png \
    && cmp -s build/rt_iso_brand.png web/brand.png && ok iso_brand_roundtrip || bad iso_brand_roundtrip
  curl -sf --compressed -H "$IAUTH" "$IB/favicon.png" -o build/rt_iso_favicon.png \
    && cmp -s build/rt_iso_favicon.png web/favicon.png && ok iso_favicon_roundtrip || bad iso_favicon_roundtrip
  # 11j. 令牌 cookie 在"内嵌资源"这条路上也必须发出来。
  #      漏发一次就够致命：首页拿不到 cookie，后续每个 /api 请求全 403，
  #      用户看到的是"报告出不来 / 点删除没反应"——单 exe 分发走的全是这条路。
  curl -s -D build/rt_iso_hdr.txt -o /dev/null -H "$IAUTH" "$IB/?t=$ITOK"
  grep -qi "^Set-Cookie: ds_token=" build/rt_iso_hdr.txt && ok iso_cookie_set || bad iso_cookie_set
  CK=$(grep -i "^Set-Cookie:" build/rt_iso_hdr.txt | head -1 | sed 's/^[Ss]et-[Cc]ookie: *//' | cut -d';' -f1)
  CS=$(curl -s -o /dev/null -w "%{http_code}" -H "Cookie: $CK" "$IB/api/status")
  [ "$CS" = "200" ] && ok iso_cookie_only_auth || bad "iso_cookie_only_auth($CS)"
else
  bad "iso_serve_up(port=$IPORT)"
fi
if [ -n "$IS_WIN" ]; then
  # 按端口找到 exe 真身杀掉（$ISRV 只是外层子 shell）
  [ -n "$IPORT" ] && IPID=$(netstat -ano 2>/dev/null | grep -i listening | grep ":$IPORT " | awk '{print $NF}' | head -1)
  [ -n "${IPID:-}" ] && taskkill //F //PID "$IPID" >/dev/null 2>&1
  kill $ISRV 2>/dev/null
else
  kill $ISRV 2>/dev/null   # exec 过：$ISRV 就是服务本体
fi

# 11k 是 Windows 专属：真点系统文件夹对话框（user32 枚举 #32770 窗口）。
# macOS 的 NSOpenPanel / GTK 选择框要图形会话才能弹，CI 里只做编译与 serve 冒烟。
if [ -n "$IS_WIN" ]; then
# 11k. 「浏览…」：真的弹出 Windows 的选择文件夹窗口，并把选中的路径拿回来。
#      这条必须真弹窗才算数——API 返回 202 只说明"作业提交了"，窗口出不出现是另一回事。
$PY - "$B" "$TOKEN" <<'PY2' && ok pick_folder_flow || bad pick_folder_flow
import ctypes, ctypes.wintypes as wt, json, os, sys, time, urllib.request
B, TOK = sys.argv[1], sys.argv[2]
user32 = ctypes.windll.user32
START = os.path.abspath("build").replace(chr(92), "/")

def api(p, b=None):
    d = json.dumps(b).encode() if b is not None else None
    r = urllib.request.Request(B + p, data=d, headers={"X-Ds-Token": TOK, "Content-Type": "application/json"})
    try:
        with urllib.request.urlopen(r) as x: return x.status, json.loads(x.read().decode())
    except urllib.error.HTTPError as e: return e.code, json.loads(e.read().decode())

def dialogs():
    out = []
    P = ctypes.WINFUNCTYPE(ctypes.c_bool, wt.HWND, wt.LPARAM)
    def cb(h, _l):
        cls = ctypes.create_unicode_buffer(64)
        user32.GetClassNameW(h, cls, 64)
        if cls.value == "#32770" and user32.IsWindowVisible(h):
            out.append(h)
        return True
    user32.EnumWindows(P(cb), 0)
    return out

# ① 提交 → 窗口必须真的出现（CI 虚拟机慢：固定 sleep 2.5s 在 runner 上等到过一次红灯
#    ——202 收了但对话框还没冒头。改成轮询等它出现，最多 30 秒）
def wait_dialog(deadline_s):
    end = time.time() + deadline_s
    while time.time() < end:
        hits = dialogs()
        if hits: return hits
        time.sleep(0.4)
    return []
code, _d = api("/api/pick-folder", {"start": START})
assert code == 202, code
hits = wait_dialog(30)
assert hits, "请求返回 202 但 30 秒内没有任何可见对话框冒出来"
# ②/③ 共用的收尾循环：发消息 → 等 busy 翻转；迟迟不翻就重发——runner 上对话框可能被
# 系统悄悄重建过（句柄变了，老句柄上的消息石沉大海，实测撞过一次：状态卡在 waiting）。
# 每几拍重新枚举一次可见 #32770 再投，直到状态离开 busy 或预算用完。
def settle(msg, wparam, st_before, tries):
    st = st_before
    for i in range(tries):
        if i % 8 == 0:
            for h in dialogs():
                user32.PostMessageW(h, msg, wparam, 0)
        time.sleep(0.5)
        _s, st = api("/api/pick-folder-status")
        if not st["busy"]: break
    return st
# ② 模拟点"确认" → 必须把当前目录的路径交回来
user32.PostMessageW(hits[0], 0x0111, 1, 0)      # WM_COMMAND / IDOK
st = settle(0x0111, 1, None, 60)
assert st and st["result"] == "picked", st
assert st["path"].replace("/", chr(92)).lower().rstrip(chr(92)) == START.replace("/", chr(92)).lower().rstrip(chr(92)), st["path"]
# ③ 再开一次 → 关掉 → 必须是"取消"而不是卡在 waiting（同样轮询等窗口，最多 30 秒）
api("/api/pick-folder", {"start": ""})
hits = wait_dialog(30)
if hits:
    user32.PostMessageW(hits[0], 0x0010, 0, 0)   # WM_CLOSE
st = settle(0x0010, 0, st, 60)
assert st["result"] == "cancelled", st
print("  弹窗/选中/取消 三条都通，拿回的路径 =", st_result if False else "OK")
PY2
fi

# 12. 回收站必须"整棵跳过"：伪造一个含 3MB 文件的回收站，扫描结果里一个字都不该提到它，
#     而且总大小不能把它算进去（用户的原话：移到回收站的东西不该再出现在清理建议里）
VB="tests/fixture_data/fixture/_vanish"
rm -rf "$VB"
if [ -n "$IS_WIN" ]; then
  mkdir -p "$VB/$RBNAME/S-1-5-21-1-1/$RFNAME/big_cache" "$VB/live"
  head -c 3000000 /dev/urandom > "$VB/$RBNAME/S-1-5-21-1-1/$RFNAME/big_cache/big.bin"
else
  mkdir -p "$VB/.Trash/big_cache" "$VB/live"
  head -c 3000000 /dev/urandom > "$VB/.Trash/big_cache/big.bin"
fi
head -c 1000 /dev/urandom > "$VB/live/keep.bin"
curl -sf -H "$AUTH" -X POST "$B/api/scan" -d "{\"mode\":\"custom\",\"root\":\"$VB\",\"skipDup\":true}" >/dev/null
for i in $(seq 1 60); do
  PH=$(curl -sf -H "$AUTH" "$B/api/status" | $PY -c "import json,sys; print(json.load(sys.stdin)['phase'])" 2>/dev/null)
  [ "$PH" = "ready" ] && break
  sleep 0.5
done
curl -sf -H "$AUTH" "$B/api/report" -o build/rt_vanish.json
if [ -n "$IS_WIN" ]; then RC_NEEDLE='$recycle.bin'; else RC_NEEDLE='.trash'; fi
$PY - "$RC_NEEDLE" <<'PY2' && ok recycle_tree_skipped || bad recycle_tree_skipped
import json, sys
needle = sys.argv[1].lower()
r = json.load(open("build/rt_vanish.json", encoding="utf-8"))
# excluded 字段本身就该记录被跳过的前缀，不参与"内容泄漏"检查
scanned = {k: v for k, v in r.items() if k != "excluded"}
blob = json.dumps(scanned, ensure_ascii=False).lower()
assert needle not in blob, ("扫描结果里出现了回收站内容", needle)
# 只剩 live/keep.bin（1000 字节）：回收站里那 3MB 不能被算进来
assert r["stats"]["total_size"] < 100000, r["stats"]["total_size"]
print("  总大小 %d 字节（回收站里的 3MB 未被计入）" % r["stats"]["total_size"])
PY2
rm -rf "$VB" 2>/dev/null

# 空间地图接口：面积诚实（铺满/不重叠/误差）/看得见（没有 0 面积的字节）/与清单面板同一套灯/守卫三连。
# 它自己起一个服务、自己扫 fixture（服务端不做单实例限制，与上面这个并存没问题）。
if TMOUT=$($PY tools/test_treemap_api.py 2>&1); then
  TMN=$(echo "$TMOUT" | grep -c '^TM_PASS')
  ok treemap_api "$TMN"
else
  echo "$TMOUT" | grep -E '^TM_(FAIL|INFO)' || true
  bad treemap_api
fi
# 反向验证：判据自己必须能红——好响应零失败、六种坏响应全被抓（否则判据失灵没人知道）
if $PY tools/test_treemap_api.py --selftest >/dev/null 2>&1; then ok treemap_selftest; else bad treemap_selftest; fi

kill $SRV 2>/dev/null
sleep 1
echo
# 如实报账给 run_tests.sh：断言条数跟着脚本内容走（快照对比裁撤后从 60 降到实数），
# 以后增删检查这里自动跟着变——run_tests 不再记死数，避免"账面 60 实际 58"的假绿。
echo "WEB_CREDITS=$PASS"
if [ "$FAIL" = "0" ]; then
  echo "WEB ACCEPT PASS ($PASS)"
else
  echo "WEB ACCEPT FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
