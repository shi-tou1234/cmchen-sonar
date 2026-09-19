#!/usr/bin/env bash
# DiskSight 总验收（T8 定稿后冻结）：一条命令跑全套，末行 ALL PASS / SOMETHING FAILED。
# 判定只依赖：build.bat、tests/、tools/ 冻结脚本 + 文件系统。任何 SKIP 不允许出现。
set -u
cd "$(dirname "$0")/.."
PASS=0; FAIL=0; CHECKS=0
ok()  { PASS=$((PASS+1)); CHECKS=$((CHECKS+${2:-1})); echo "PASS $1"; }
bad() { FAIL=$((FAIL+1)); echo "FAIL $1"; }
say() { echo "--- $1"; }

say "build"
if cmd //c build.bat cli 2>&1 | grep -q CLI_BUILD_OK; then ok build_cli; else bad build_cli; fi
if cmd //c build.bat guic 2>&1 | grep -q GUIC_BUILD_OK; then ok build_guic; else bad build_guic; fi

say "font cover"
if python tools/font_cover.py >/dev/null 2>&1; then ok font_cover; else bad font_cover; fi

say "T1 fixture scan"
python tools/make_fixture.py >/dev/null || bad fixture_gen
./build/dsight_cli.exe --dump-json "tests/fixture_data/fixture" build/rt_dump.json >/dev/null || bad dump_run
if python tools/fixture_check.py build/rt_dump.json >/dev/null 2>&1; then ok fixture_check 15; else bad fixture_check; fi

say "T1.5 plan modes"
if python tests/test_plan_check.py build/dsight_cli.exe >/dev/null 2>&1; then ok plan_check 5; else bad plan_check; fi

say "T2 treemap unit"gcc -std=c99 -O2 -Wall -Wextra -D__USE_MINGW_ANSI_STDIO=1 -Isrc tests/test_treemap.c src/treemap.c -o build/test_treemap.exe 2>/dev/null || bad treemap_build
TP=$(./build/test_treemap.exe | grep -c '^TT_PASS')
TF=$(./build/test_treemap.exe | grep -c '^TT_FAIL')
if [ "$TP" -ge 9 ] && [ "$TF" = "0" ]; then ok treemap_normal "$TP"; else bad "treemap_normal(pass=$TP fail=$TF)"; fi
./build/test_treemap.exe --bad >/dev/null 2>&1 && ok treemap_bad_mode || bad treemap_bad_mode

say "T3 top-k"
TD=$(python tools/fixture_check.py build/rt_dump.json 2>/dev/null | grep -cE '^PASS top_(files|dirs)')
if [ "$TD" = "2" ]; then ok topk_lists; else bad topk_lists; fi

say "T4 dedup"
./build/dsight_cli.exe --dup-json "tests/fixture_data/fixture" build/rt_dup.json >/dev/null || bad dup_run
if python tests/test_dedup_check.py build/rt_dup.json >/dev/null 2>&1; then ok dedup_check 4; else bad dedup_check; fi

say "T5 tiers"
./build/dsight_cli.exe --tiers-json "tests/fixture_data/fixture" build/rt_tiers.json >/dev/null || bad tiers_run
if python tests/test_tiers_check.py build/rt_tiers.json >/dev/null 2>&1; then ok tiers_check 5; else bad tiers_check; fi

say "T6 trash"
printf 'rt probe' > build/ds_rt_probe.txt
if ./build/dsight_cli.exe --trash "build/ds_rt_probe.txt" >/dev/null 2>&1; then ok trash_ok; else bad trash_ok; fi
if [ ! -f build/ds_rt_probe.txt ]; then ok trash_gone; else bad trash_gone; fi
./build/dsight_cli.exe --trash "build/definitely_missing_xyz.bin" >/dev/null 2>&1
[ $? -ne 0 ] && ok trash_missing_nonzero || bad trash_missing_nonzero
GH=$(grep -rcE "DeleteFileW|remove\(|_unlink" src/ | awk -F: '{s+=$2} END{print s+0}')
[ "$GH" = "0" ] && ok no_permanent_delete_api || bad "no_permanent_delete_api($GH)"

say "T7 snapshot diff"
./build/dsight_cli.exe --snap-save "tests/fixture_data/fixture" build/rtA.dsnk >/dev/null || bad snapA
python - <<'PYEOF' || bad extra_write
open('tests/fixture_data/fixture/g/00/extra10m.bin','wb').write(b'E'*(10*1024*1024))
PYEOF
./build/dsight_cli.exe --snap-save "tests/fixture_data/fixture" build/rtB.dsnk >/dev/null || bad snapB
./build/dsight_cli.exe --snap-diff build/rtA.dsnk build/rtB.dsnk build/rt_diff.json >/dev/null || bad snap_diff
if python tests/test_snap_check.py build/rt_diff.json >/dev/null 2>&1; then ok snap_check 4; else bad snap_check; fi
cp build/rtA.dsnk build/rtCorrupt.dsnk
python - <<'PYEOF'
d=bytearray(open('build/rtCorrupt.dsnk','rb').read()); d[len(d)//2]^=1; open('build/rtCorrupt.dsnk','wb').write(d)
PYEOF
./build/dsight_cli.exe --snap-info build/rtCorrupt.dsnk >/dev/null 2>&1
[ $? -eq 5 ] && ok snap_crc_reject || bad snap_crc_reject
rm -f tests/fixture_data/fixture/g/00/extra10m.bin

say "T8 shots + frames"
( cd build && DS_HIDDEN=1 DS_FRAMES=600 DS_SHOTS=rt DS_ROOT="../tests/fixture_data/fixture" ./dsight_gui_console.exe 2>rt_log.txt )
SH_EXIT=$?
[ "$SH_EXIT" = "0" ] && ok gui_600_frames || bad gui_600_frames
EG=$(grep -c ERROR build/rt_log.txt || true)
[ "${EG:-0}" = "0" ] && ok gui_zero_error || bad "gui_zero_error($EG)"
JUD=$(python - <<'PYEOF'
from PIL import Image
import numpy as np
n=0
for k in ('main','tree','dup'):
    im=np.asarray(Image.open(f'build/rt_{k}.png').convert('RGB')).reshape(-1,3)
    if len(np.unique(im,axis=0))>=3000: n+=1
print(n)
PYEOF
)
[ "$JUD" = "3" ] && ok shots_color_judge 3 || bad "shots_color_judge($JUD/3)"

say "T8 wiring"
grep -q "GetMouseWheelMove" src/gui_main.c && grep -q "scroll_list" src/gui_main.c && ok gui_scroll_wired || bad gui_scroll_wired
grep -q "MOUSE_BUTTON_RIGHT" src/gui_main.c && grep -q "draw_rmenu" src/gui_main.c && ok gui_context_menu_wired || bad gui_context_menu_wired

echo
if [ "$FAIL" = "0" ]; then
  echo "ALL PASS assertions=$CHECKS skipped=0"
else
  echo "SOMETHING FAILED: $FAIL (pass=$PASS)"
  exit 1
fi
