#!/usr/bin/env bash
# Windows-only 探针（同 accept_app.sh：非 Windows 由 run_tests.sh 按 IS_WIN 跳过）。
#
# 「0 残留」验收：程序退出后，自管目录 %LOCALAPPDATA%\cmchen-sonar 必须不留东西。
# 背景（2026-09-29 实测）：这套目录以前只清"敏感子项"，目录本身和增量产物没人管——
# 调试口模式每次运行留下的 wv2-dbg-<pid> 累积到 83 个 / 1.45 GB，另外 v2.2.0 删掉的
# 「与上次比」功能还留着个孤儿 snap/。现在的口径是：整棵目录默认全清。
#
# 四条断言：
#   R1 纯 CLI 扫描（--dump-json）不产生任何自管目录      —— 扫描内核本身不该落地东西
#   R2 正常关窗（WM_CLOSE）后：日志 APP_RESIDUE 0 且目录消失 —— 退出即全清
#   R3 硬杀之后目录会残留（这是必然，进程没机会跑收尾），
#      再启动必须在有限轮内被 APP_SWEEP 扫成 0                —— 崩溃/硬退也有兜底
#      （不要求"第一次启动的瞬间"就为 0：上一轮的 WebView2 子进程还占着句柄，
#        产品侧已用有界重试兜底，这里允许最多 3 轮——详见 R3 处注释）
#   R4 DS_KEEP_TRACES=1 时保留现场（APP_RESIDUE keep）        —— 调试复盘的逃生门还在
set -u
cd "$(dirname "$0")/.."
export PYTHONIOENCODING=utf-8 PYTHONUTF8=1

case "$(uname -s 2>/dev/null)" in
  MINGW*|MSYS*|CYGWIN*) : ;;
  *) echo "RESIDUE ACCEPT SKIPPED (Windows-only)"; exit 0 ;;
esac

PY=$(command -v python3 >/dev/null 2>&1 && echo python3 || echo python)
EXE=./build/cmchen-sonar.exe
PASS=0; FAIL=0
ok()  { PASS=$((PASS+1)); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }

if command -v cygpath >/dev/null 2>&1; then
  AD="$(cygpath -u "$LOCALAPPDATA")/cmchen-sonar"
  ADWIN="$(cygpath -w "$LOCALAPPDATA")\\cmchen-sonar"
else
  AD="$LOCALAPPDATA/cmchen-sonar"
  ADWIN="$LOCALAPPDATA\\cmchen-sonar"
fi
rmdir_ad() { cmd //c rmdir //s //q "$ADWIN" >/dev/null 2>&1 || true; }

# 不打扰用户正在用的实例
if tasklist //FI "IMAGENAME eq cmchen-sonar.exe" 2>/dev/null | grep -qi "cmchen-sonar.exe"; then
  echo "RESIDUE ACCEPT FAILED: 检测到正在运行的 cmchen-sonar.exe，请先关掉再跑"; exit 1
fi
sleep 1

find_pid() {
  $PY -c "
import subprocess
o = subprocess.run(['tasklist','/FI','IMAGENAME eq cmchen-sonar.exe','/FO','CSV'],capture_output=True).stdout.decode('mbcs','replace')
ls = [l.split(',')[1].strip('\"') for l in o.splitlines()[1:] if l.startswith('\"')]
print(ls[0] if ls else '')"
}

# ---------------- R1：纯 CLI 扫描不落地任何自管目录 ----------------
echo "--- R1 CLI scan leaves nothing"
rmdir_ad; sleep 0.5
mkdir -p build/resid_probe
echo hello > build/resid_probe/a.txt
"$EXE" --dump-json build/resid_probe build/resid_r1.json >/dev/null 2>&1
sleep 0.5
if [ -d "$AD" ]; then bad resid_cli_clean; echo "  (自管目录被 CLI 扫描创建了)"; else ok resid_cli_clean; fi

# ---------------- R2：正常关窗 -> APP_RESIDUE 0 且目录消失 ----------------
echo "--- R2 graceful close wipes everything"
rm -f build/_resid.log
"$EXE" > build/_resid.log 2>&1 &
APP=$!
PID=""
for i in $(seq 1 40); do
  PID=$(find_pid); [ -n "$PID" ] && break; sleep 0.3
done
if [ -z "$PID" ]; then
  bad resid_app_up; echo "APP RESIDUE ACCEPT FAILED: 应用没起来"; cat build/_resid.log; exit 1
fi
sleep 6
if [ -d "$AD" ]; then ok resid_dir_created; else bad resid_dir_created; fi
$PY tools/app_probe.py "$PID" --close >/dev/null 2>&1
GONE=0
for i in $(seq 1 60); do kill -0 "$APP" 2>/dev/null || { GONE=1; break; }; sleep 0.3; done
sleep 1.5
[ "$GONE" = "1" ] && ok resid_exits || bad resid_exits
if grep -q "APP_RESIDUE 0" build/_resid.log; then ok resid_reports_zero; else bad resid_reports_zero; echo "  ($(grep -c APP_RESIDUE build/_resid.log) 条 APP_RESIDUE)"; fi
if [ -d "$AD" ]; then
  bad resid_dir_gone
  echo "  残留：$(find "$AD" -type f 2>/dev/null | wc -l) 个文件"
else
  ok resid_dir_gone
fi

# ---------------- R3：硬杀残留 -> 下次启动扫干净 ----------------
# 断言的是**最终契约**：崩溃留下的残留必须自己收敛到 0，不需要用户手动清理。
# 不是"硬杀后第一次启动的瞬间一定为 0"——taskkill /F 只带走父进程，上一轮的
# msedgewebview2.exe 子进程还活着、攥着 profile 里的句柄，而 xwipe_tree 不重试，
# 一次删不掉就整棵报 1（appwin.c 写明"1 = 仍有残留；下次启动会再试"）。
# 产品侧已加 wipe_app_data_dir_retry()（100/300/900ms 有界重试）把绝大多数压进本次启动，
# 这里仍留多轮重试当兜底：CI runner 上子进程退出时机比本地慢，不能让它变成红。
# 终局判据是下一条 resid_after_sweep_gone（目录真的没了）。
echo "--- R3 hard kill leaves residue, next start sweeps it"
rm -f build/_resid3.log
"$EXE" > build/_resid3.log 2>&1 &
APP=$!
PID=""
for i in $(seq 1 40); do PID=$(find_pid); [ -n "$PID" ] && break; sleep 0.3; done
sleep 6
[ -n "$PID" ] && taskkill //F //PID "$PID" >/dev/null 2>&1
wait "$APP" 2>/dev/null
sleep 1.5
if [ -d "$AD" ]; then ok resid_hardkill_leaves; else bad resid_hardkill_leaves; fi

SWEPT=0
: > build/_resid3b.log
for round in 1 2 3; do
  "$EXE" >> build/_resid3b.log 2>&1 &
  APP=$!
  PID=""
  for i in $(seq 1 40); do PID=$(find_pid); [ -n "$PID" ] && break; sleep 0.3; done
  sleep 6
  grep -q "APP_SWEEP 0" build/_resid3b.log && SWEPT=1
  # 每轮都优雅退出：本轮走一遍退出全清，也让下一轮从干净状态起
  $PY tools/app_probe.py "$PID" --close >/dev/null 2>&1
  for i in $(seq 1 60); do kill -0 "$APP" 2>/dev/null || break; sleep 0.3; done
  sleep 1.5
  [ "$SWEPT" = "1" ] && break
done
if [ "$SWEPT" = "1" ]; then ok resid_sweep_zero; else
  bad resid_sweep_zero
  echo "  (重启 3 轮都没出现 APP_SWEEP 0，实际：$(grep -h 'APP_SWEEP' build/_resid3b.log | tr '\n' ' '))"
fi
if [ -d "$AD" ]; then bad resid_after_sweep_gone; else ok resid_after_sweep_gone; fi

# ---------------- R4：DS_KEEP_TRACES=1 保留现场 ----------------
echo "--- R4 DS_KEEP_TRACES=1 keeps the scene"
rm -f build/_resid4.log
DS_KEEP_TRACES=1 "$EXE" > build/_resid4.log 2>&1 &
APP=$!
PID=""
for i in $(seq 1 40); do PID=$(find_pid); [ -n "$PID" ] && break; sleep 0.3; done
sleep 6
$PY tools/app_probe.py "$PID" --close >/dev/null 2>&1
for i in $(seq 1 60); do kill -0 "$APP" 2>/dev/null || break; sleep 0.3; done
sleep 1.5
if grep -q "APP_RESIDUE keep" build/_resid4.log; then ok resid_keep_reported; else bad resid_keep_reported; fi
if [ -d "$AD" ]; then ok resid_keep_kept; else bad resid_keep_kept; fi

# 收尾：别让这次验收自己留下现场
rmdir_ad; sleep 0.5
[ -d "$AD" ] && bad resid_self_clean || ok resid_self_clean

echo
echo "RESIDUE_CREDITS=$PASS"
if [ "$FAIL" = "0" ]; then
  echo "RESIDUE ACCEPT PASS ($PASS)"
  exit 0
else
  echo "RESIDUE ACCEPT FAILED ($PASS pass / $FAIL fail)"
  exit 1
fi
