#!/usr/bin/env bash
# cmchen Sonar —— POSIX（macOS / Linux）侧验收。
#
# 与 Windows 的 tools/run_tests.sh 覆盖**同一批性质**，但断言写法按平台改写：
#   · 盘符/固定盘集合 → POSIX 只有一个 "/"
#   · 回收站 → freedesktop Trash 规范（不是 $Recycle.Bin）
#   · 原生弹窗 / 应用窗口 → POSIX 走 zenity-kdialog-osascript / 系统浏览器（CI 里没有图形环境，
#     所以这两条只做"接口存在且不崩"的冒烟，不做真点击）
# 判卷基准（tests/fixture_data/manifest.json）与 Windows 完全共用：同一个 fixture、
# 同一套统计口径，这样"Windows 上验过的扫描语义"在 POSIX 上也是同一份判据。
#
# 末行 ALL PASS / SOMETHING FAILED；任何 SKIP 都不允许出现。
set -u
cd "$(dirname "$0")/.."
PASS=0; FAIL=0; CHECKS=0
ok()  { PASS=$((PASS+1)); CHECKS=$((CHECKS+${2:-1})); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }
say() { echo "--- $1"; }

EXE=./build/cmchen-sonar
mkdir -p build   # 后面要把构建/测试日志写进去，先确保目录在

say "build"
# 构建失败必须把编译器原话打出来（原来这里是 make -s >/dev/null 2>&1，把报错全吞了，
# CI 日志里只剩一句 FAIL build_posix —— 排查一次要重跑一整轮 CI）。
make > build/rt_make.log 2>&1
if [ -x "$EXE" ]; then
  ok build_posix
else
  bad build_posix
  echo "--- 构建失败，make 输出（末尾 60 行）---"
  tail -60 build/rt_make.log
  echo "--- 完整日志见 build/rt_make.log ---"
fi

say "P1 fixture 扫描口径（与 Windows 同一份 manifest）"
python3 tools/make_fixture.py >/dev/null 2>&1 || bad fixture_gen
"$EXE" --dump-json "tests/fixture_data/fixture" build/rt_dump.json >/dev/null 2>&1 || bad dump_run
if python3 tools/fixture_check.py build/rt_dump.json > build/rt_fxchk.log 2>&1; then ok fixture_check 15; else bad fixture_check; echo "--- fixture_check 差异（前 40 行）---"; head -40 build/rt_fxchk.log; fi

say "P2 扫描计划（POSIX：固定盘 = /，quick 跳过系统目录）"
if python3 - "$EXE" <<'PYEOF'
import json, subprocess, sys
exe = sys.argv[1]
def run_plan(mode, root=None):
    cmd = [exe, "--plan", mode]
    if root is not None: cmd += ["--root", root]
    p = subprocess.run(cmd, capture_output=True, text=True)
    return p.returncode, (json.loads(p.stdout.strip().splitlines()[0]) if p.returncode == 0 else None)
rc, full = run_plan("full")
assert rc == 0 and full["roots"] == ["/"], (rc, full)
rc, quick = run_plan("quick")
assert rc == 0 and quick["roots"] == ["/"], (rc, quick)
# quick 必须真的跳过系统目录，否则等于没快
for must in ("/proc/", "/sys/", "/usr/"):
    assert must in quick["excluded"], (must, quick["excluded"])
rc, custom = run_plan("custom", "tests/fixture_data/fixture")
assert rc == 0 and custom["roots"] == ["tests/fixture_data/fixture"], (rc, custom)
# 排除表只收"扫描范围内的回收站"（POSIX 回收站在 HOME 下）。
# root 在仓库子目录、回收站不在其中 → excluded 必须为空——塞进 root 外的
# 排除项毫无意义（扫描层拿"根+相对段"比对，永远比不中）。
assert custom["excluded"] == [], custom["excluded"]
# 而 root 覆盖 HOME 时，home 回收站必须进排除表（否则"删了重扫还在"会复发）
import os
rc, homeplan = run_plan("custom", os.path.expanduser("~"))
assert rc == 0, (rc, homeplan)
assert any("Trash" in e or ".Trash" in e for e in homeplan["excluded"]), homeplan["excluded"]
assert run_plan("custom")[0] != 0, "custom 缺 --root 应报错"
assert run_plan("bogus")[0] != 0, "坏 mode 应报错"
PYEOF
then ok plan_posix 6; else bad plan_posix; fi

say "P3 去重（与 Windows 同一判据）"
"$EXE" --dup-json "tests/fixture_data/fixture" build/rt_dup.json >/dev/null 2>&1 || bad dup_run
if python3 tests/test_dedup_check.py build/rt_dup.json >/dev/null 2>&1; then ok dedup_check 4; else bad dedup_check; fi

say "P4 三盏灯"
"$EXE" --tiers-json "tests/fixture_data/fixture" build/rt_tiers.json >/dev/null 2>&1 || bad tiers_run
if python3 tests/test_tiers_check.py build/rt_tiers.json >/dev/null 2>&1; then ok tiers_check 5; else bad tiers_check; fi

say "P5 快照与 diff"
"$EXE" --snap-save "tests/fixture_data/fixture" build/rtA.dsnk >/dev/null || bad snapA
python3 - <<'PYEOF'
open('tests/fixture_data/fixture/g/00/extra10m.bin','wb').write(b'E'*(10*1024*1024))
PYEOF
"$EXE" --snap-save "tests/fixture_data/fixture" build/rtB.dsnk >/dev/null || bad snapB
"$EXE" --snap-diff build/rtA.dsnk build/rtB.dsnk build/rt_diff.json >/dev/null || bad snap_diff
if python3 tests/test_snap_check.py build/rt_diff.json >/dev/null 2>&1; then ok snap_check 4; else bad snap_check; fi
cp build/rtA.dsnk build/rtCorrupt.dsnk
python3 - <<'PYEOF'
d=bytearray(open('build/rtCorrupt.dsnk','rb').read()); d[len(d)//2]^=1; open('build/rtCorrupt.dsnk','wb').write(d)
PYEOF
"$EXE" --snap-info build/rtCorrupt.dsnk >/dev/null 2>&1
[ $? -eq 5 ] && ok snap_crc_reject || bad snap_crc_reject
rm -f tests/fixture_data/fixture/g/00/extra10m.bin

say "P6 内嵌资源（AES-256 往返；这份 crypto.c 是三平台共用的）"
"$EXE" --assets-info > build/rt_assets.txt 2>&1
if python3 - <<'PYEOF'
import json
man = json.load(open("tools/asset_manifest.json", encoding="utf-8"))
got = {}
for line in open("build/rt_assets.txt", encoding="utf-8"):
    p = line.split()
    if p and p[0] == "ASSET":
        got[p[1]] = (int(p[2].split("=")[1]), int(p[3].split("=")[1]))
assert got, "没有解出任何资源"
assert set(got) == {"/" + k for k in man}, (sorted(got), sorted(man))
for name, v in man.items():
    assert got["/" + name] == (v["gz_len"], v["fnv1a32"]), (name, got["/" + name], v)
PYEOF
then ok assets_roundtrip; else bad assets_roundtrip; fi

say "P7 回收站语义（freedesktop Trash 规范，用临时 XDG_DATA_HOME 做隔离，不碰真回收站）"
TRASHROOT="$PWD/build/trash_home"
rm -rf "$TRASHROOT"; mkdir -p "$TRASHROOT"
printf 'posix probe' > build/ds_rt_probe.txt
if XDG_DATA_HOME="$TRASHROOT" "$EXE" --trash "build/ds_rt_probe.txt" >/dev/null 2>&1; then ok trash_ok; else bad trash_ok; fi
[ ! -f build/ds_rt_probe.txt ] && ok trash_gone || bad trash_gone
# 规范硬要求：files/ 与 info/<name>.trashinfo 必须成对，否则文件成"孤儿"（系统回收站里看不到、还原不了）
if python3 - "$TRASHROOT" <<'PYEOF'
import pathlib, sys, urllib.parse
root = pathlib.Path(sys.argv[1]) / "Trash"
files = sorted(p.name for p in (root / "files").iterdir())
infos = sorted(p.name for p in (root / "info").iterdir())
assert len(files) == 1 and files == ["ds_rt_probe.txt"], files
assert infos == ["ds_rt_probe.txt.trashinfo"], infos
txt = (root / "info" / infos[0]).read_text(encoding="utf-8")
assert txt.startswith("[Trash Info]"), txt
line = [l for l in txt.splitlines() if l.startswith("Path=")][0][5:]
decoded = urllib.parse.unquote(line)
assert decoded.endswith("build/ds_rt_probe.txt"), decoded
assert any(l.startswith("DeletionDate=") for l in txt.splitlines()), txt
PYEOF
then ok trash_spec_pairing 5; else bad trash_spec_pairing; fi
# 跨设备的路径必须被拒绝（本程序宁可不删，也不做"拷贝+删除"这种等于永久删除的事）
if XDG_DATA_HOME="$TRASHROOT" "$EXE" --trash "/" >/dev/null 2>&1; then bad trash_root_refused; else ok trash_root_refused; fi
if XDG_DATA_HOME="$TRASHROOT" "$EXE" --trash "build/definitely_missing_xyz.bin" > build/rt_trash_gone.txt 2>&1; then bad trash_missing_nonzero; else ok trash_missing_nonzero; fi
grep -q "code=gone" build/rt_trash_gone.txt && ok trash_gone_code || bad trash_gone_code

say "P8 删除红线（物理删除只许在 purge.c）"
if python3 - <<'PYEOF'
import pathlib, re
def text(name): return pathlib.Path("src", name).read_text(encoding="utf-8", errors="replace")
impls = {"plat_win.c", "plat_posix.c"}
bad = []
for p in sorted(pathlib.Path("src").glob("*.c")):
    if p.name in impls: continue
    lines = text(p.name).splitlines()
    for i, l in enumerate(lines, 1):
        if "plat_unlink(" not in l and "plat_rmdir(" not in l: continue
        if p.name == "purge.c": continue
        near = "\n".join(lines[max(0, i-4):i+3])
        if p.name == "webserver.c" and "plat_temp_dir" in near and "cmchen-sonar" in near: continue
        bad.append((p.name, i))
assert not bad, bad
assert not re.search(r"plat_unlink|plat_rmdir|unlink\s*\(|remove\s*\(", text("trash.c"))
PYEOF
then ok purge_confined; else bad purge_confined; fi

say "P9 HTTP 服务（令牌闸门 + 基本接口）"
DS_NO_OPEN=1 "$EXE" --serve > build/rt_serve.log 2>&1 &
SRV=$!
trap 'kill $SRV 2>/dev/null' EXIT
LINE=""
for _ in $(seq 1 100); do
  LINE=$(grep -m1 '^SERVE ' build/rt_serve.log 2>/dev/null || true)
  [ -n "$LINE" ] && break
  sleep 0.1
done
if [ -n "$LINE" ]; then ok serve_started; else bad serve_started; fi
BASE=$(printf '%s' "$LINE" | sed -n 's/^SERVE \(http[^ ]*\) .*/\1/p')
TOK=$(printf '%s' "$BASE" | sed -n 's/.*?t=\(.*\)$/\1/p')
# 只绑回环：从 SERVE 行里必须看到 127.0.0.1
case "$BASE" in http://127.0.0.1:*) ok serve_loopback_only ;; *) bad serve_loopback_only ;; esac
# 无令牌必须 403（连界面代码都拿不到）
CODE=$(curl -s -o /dev/null -w '%{http_code}' "${BASE%%\?*}api/disks" || echo 000)
[ "$CODE" = "403" ] && ok no_token_403 || bad "no_token_403($CODE)"
# 带令牌要能拿到盘列表（POSIX 就一个 "/"）
curl -sf "${BASE%%\?*}api/disks?t=$TOK" -o build/rt_disks.json && ok disks_ok || bad disks_ok
if python3 - <<'PYEOF'
import json
d = json.load(open("build/rt_disks.json", encoding="utf-8"))["disks"]
assert len(d) >= 1, d
for x in d:
    assert {"letter", "type", "total", "used", "free"} <= set(x), x
assert d[0]["letter"] == "/", d
assert d[0]["total"] > 0, d
PYEOF
then ok disks_shape; else bad disks_shape; fi
# Host 白名单：拿一个外部域名当 Host 必须被拒（防 DNS 重绑定）
CODE=$(curl -s -o /dev/null -w '%{http_code}' -H 'Host: evil.example.com' "${BASE%%\?*}api/disks?t=$TOK" || echo 000)
[ "$CODE" = "403" ] && ok host_whitelist || bad "host_whitelist($CODE)"
# 扫描一轮并等 ready，报告要能出来
curl -sf -X POST -H "X-Ds-Token: $TOK" -d '{"mode":"custom","root":"tests/fixture_data/fixture"}' \
     "${BASE%%\?*}api/scan" >/dev/null && ok scan_accepted || bad scan_accepted
READY=0
for _ in $(seq 1 200); do
  PH=$(curl -s "${BASE%%\?*}api/status?t=$TOK" | python3 -c 'import json,sys; print(json.load(sys.stdin)["phase"])' 2>/dev/null || echo "?")
  [ "$PH" = "ready" ] && READY=1 && break
  [ "$PH" = "error" ] && break
  sleep 0.2
done
[ "$READY" = "1" ] && ok scan_reaches_ready || bad "scan_reaches_ready($PH)"
curl -sf "${BASE%%\?*}api/report?t=$TOK" -o build/rt_report.json && ok report_ok || bad report_ok
if python3 - <<'PYEOF'
import json
r = json.load(open("build/rt_report.json", encoding="utf-8"))
assert r.get("stats", {}).get("files", 0) > 0, r.get("stats")
PYEOF
then ok report_shape; else bad report_shape; fi
# 告别信：服务收到后应当自己退出（宽限期 5 秒；这里给足时间）
curl -s "${BASE%%\?*}api/bye?t=$TOK" >/dev/null || true
GONE=0
for _ in $(seq 1 100); do
  kill -0 $SRV 2>/dev/null || { GONE=1; break; }
  sleep 0.2
done
[ "$GONE" = "1" ] && ok bye_exits || bad bye_exits
# 关键回归（v2.0.0 修的 P0）：进程退出后监听端口必须已经释放
if [ "$GONE" = "1" ]; then
  PORT=$(printf '%s' "$BASE" | sed -n 's|http://127.0.0.1:\([0-9]*\).*|\1|p')
  if python3 - "$PORT" <<'PYEOF'
import socket, sys
port = int(sys.argv[1])
s = socket.socket()
s.setsockopt(socket.SOL_SOCKET, socket.SO_REUSEADDR, 1)
try:
    s.bind(("127.0.0.1", port))   # 还能绑上 = 端口已释放
except OSError as e:
    raise SystemExit(f"端口 {port} 仍被占：{e}")
finally:
    s.close()
PYEOF
  then ok port_released; else bad port_released; fi
fi
trap - EXIT; kill $SRV 2>/dev/null || true

echo
if [ "$FAIL" = "0" ]; then
  echo "ALL PASS assertions=$CHECKS skipped=0"
else
  echo "SOMETHING FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
