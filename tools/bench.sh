#!/usr/bin/env bash
# tools/bench.sh — 性能基准：扫描速度 / 去重吞吐 / 峰值内存。产出实测数字给报告与答辩用。
# 用法：bash tools/bench.sh            （生成临时数据 → 跑完自动删）
#       bash tools/bench.sh --keep     （保留 build/bench_data 供复查）
# 数据规模：20,000 个文件 ≈ 450MB（固定种子，可复现）；含 20 组 × 3 份 × 512KB 的重复文件。
# 计时口径：冷跑 = 生成后第一次（OS 页缓存最冷）；热跑 = 其后 3 次取中位数。
set -u
cd "$(dirname "$0")/.."
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1
PY=$(command -v python3 >/dev/null 2>&1 && echo python3 || echo python)
IS_WIN=0
case "$(uname -s 2>/dev/null)" in MINGW*|MSYS*|CYGWIN*) IS_WIN=1 ;; esac
if [ "$IS_WIN" = "1" ]; then EXE=./build/cmchen-sonar.exe; else EXE=./build/cmchen-sonar; fi
[ -x "$EXE" ] || { echo "先构建：bash tools/run_tests.sh 或 make"; exit 1; }

KEEP=0
[ "${1:-}" = "--keep" ] && KEEP=1
DATA=build/bench_data
rm -rf "$DATA"

echo "== 生成基准数据（20,000 文件，固定种子）=="
$PY - "$DATA" <<'PYGEN'
import os, random, sys, json
root = sys.argv[1]
rng = random.Random(42)
nfiles = 0
total = 0
os.makedirs(root, exist_ok=True)
for d in range(20):                       # 20 个一级目录
    dd = os.path.join(root, "d%02d" % d)
    os.makedirs(dd, exist_ok=True)
    for s in range(40):                   # 每个 40 个子目录
        sd = os.path.join(dd, "s%02d" % s)
        os.makedirs(sd, exist_ok=True)
        for f in range(24):               # 每个子目录 24 个文件 = 19200
            sz = rng.randrange(0, 24 * 1024)
            with open(os.path.join(sd, "f%03d.bin" % f), "wb") as fh:
                fh.write(rng.randbytes(sz))
            nfiles += 1; total += sz
for f in range(800):                      # 800 个大文件 50~400KB
    sz = rng.randrange(50 * 1024, 400 * 1024)
    with open(os.path.join(root, "big%03d.bin" % f), "wb") as fh:
        fh.write(rng.randbytes(sz))
    nfiles += 1; total += sz
for g in range(20):                       # 20 组重复：3 份 × 512KB 同内容
    blob = rng.randbytes(512 * 1024)
    for c in range(3):
        with open(os.path.join(root, "dup_g%02d_c%d.bin" % (g, c)), "wb") as fh:
            fh.write(blob)
        nfiles += 1; total += 512 * 1024
json.dump({"files": nfiles, "bytes": total}, open("build/bench_meta.json", "w"))
print("   文件 %d 个，共 %.1f MB" % (nfiles, total / 1e6))
PYGEN

echo "== 跑基准（dump-json ×4、dup-json ×3，首趟记冷跑）=="
$PY - "$EXE" "$DATA" <<'PYRUN'
import json, subprocess, sys, time
exe, data = sys.argv[1], sys.argv[2]
meta = json.load(open("build/bench_meta.json"))
def timed(args):
    t0 = time.perf_counter()
    r = subprocess.run([exe] + args, capture_output=True)
    dt = time.perf_counter() - t0
    if r.returncode != 0:
        print("RUN FAIL:", args, r.stderr.decode("utf-8", "replace")[:300]); sys.exit(1)
    return dt
dump = [timed(["--dump-json", data, "build/bench_dump.json"]) for _ in range(4)]
dup  = [timed(["--dup-json",  data, "build/bench_dup.json"])  for _ in range(3)]
# 峰值内存：进程退出后 PeakWorkingSet64 会归零（实测），只能活着采样——10ms 轮询
# WorkingSet64 取最大。挂在去重那一趟上（最慢、还要建哈希表，是整条流水线的峰值）；
# 轮询是下界估计，标注清楚。
ps = ("$p = Start-Process -FilePath '{exe}' -ArgumentList '--dup-json','{data}','build/bench_dup.json'"
      " -PassThru -NoNewWindow -RedirectStandardOutput build/_bench_out.txt -RedirectStandardError build/_bench_err.txt;"
      " $max = 0; while (-not $p.HasExited) {{ $ws = (Get-Process -Id $p.Id -ErrorAction SilentlyContinue).WorkingSet64;"
      " if ($ws -gt $max) {{ $max = $ws }}; Start-Sleep -Milliseconds 10 }};"
      " [math]::Round($max/1MB,1)").format(exe=exe, data=data)
rss_raw = subprocess.run(["powershell", "-NoProfile", "-Command", ps], capture_output=True, text=True).stdout.strip()
rss = rss_raw.splitlines()[-1].strip() if rss_raw else "?"
try:
    float(rss)
except ValueError:
    rss = "?"
med = lambda xs: sorted(xs)[len(xs) // 2]
mb = meta["bytes"] / 1e6
out = {
    "files": meta["files"], "MB": round(mb, 1),
    "scan_first_s": round(dump[0], 2),  "scan_first_MBs": round(mb / dump[0], 1),
    "scan_warm_s": round(med(dump[1:]), 2), "scan_warm_MBs": round(mb / med(dump[1:]), 1),
    "scan_warm_files_s": round(meta["files"] / med(dump[1:])),
    "dedup_s": round(med(dup), 2), "dedup_MBs": round(mb / med(dup), 1),
    "peak_rss_MB": rss,
}
json.dump(out, open("build/bench_result.json", "w"), indent=1)
print("""
== 结果（build/bench_result.json）==
文件数        %(files)d 个 / %(MB)s MB
扫描·首趟     %(scan_first_s)s s   = 枚举 %(scan_first_MBs)s MB/s（生成完页缓存即热，非真冷启）
扫描·热跑     %(scan_warm_s)s s   = 枚举 %(scan_warm_MBs)s MB/s（%(scan_warm_files_s)s 文件/s，3 趟中位）
              ↑ 扫描只读元数据不读内容，MB/s 是"每秒枚举到的文件量"
去重·热跑     %(dedup_s)s s   = %(dedup_MBs)s MB/s（这一步才真读内容做 xxHash，3 趟中位）
峰值内存      %(peak_rss_MB)s MB（去重趟 10ms 采样，下界；含扫描树 + 哈希表 + 字符串池）
""" % out)
PYRUN

if [ "$KEEP" != "1" ]; then rm -rf "$DATA" build/bench_meta.json; echo "（基准数据已清理；--keep 可保留）"; fi
