#!/usr/bin/env python3
"""font_cover.py — 缺字防线（冻结）：src/*.c/h 字符串字面量的码点集 ⊖ 已载码点集 必须为空。
已载 = ASCII 32..126 + U+FF01..FF5E + 0x3001 0x3002 0x00B7 0x2014 + U+4E00..U+9FA5（src/font.c 同源）。
注释被剥掉再查。非 ASCII 出现在非 UI 字符串里也算——宁可严。"""
import re
import sys
from pathlib import Path

def loaded():
    s = set(range(32, 127))
    s |= set(range(0xFF01, 0xFF5F))
    s |= {0x3001, 0x3002, 0x00B7, 0x00D7, 0x2014}
    s |= set(range(0x4E00, 0x9FA6))
    return s

STR_RE = re.compile(r'"((?:[^"\\\n]|\\.)*)"')
def main():
    ld = loaded()
    bad = []
    src = Path(__file__).resolve().parent.parent / "src"
    for f in sorted(src.iterdir()):
        if f.suffix not in (".c", ".h"):
            continue
        text = f.read_text(encoding="utf-8")
        text = re.sub(r"/\*.*?\*/", "", text, flags=re.S)
        text = re.sub(r"//[^\n]*", "", text)
        for m in STR_RE.finditer(text):
            lit = m.group(1)
            if "fmt" in lit or "%l" in lit or "%d" in lit or ":" in lit and "{" in lit:
                pass
            for ch in lit:
                cp = ord(ch)
                if cp not in ld and ch not in "\\nrt0'\"":
                    bad.append((f.name, hex(cp), ch))
    if bad:
        for b in bad[:20]:
            print("FONT_GAP %s U+%s '%s'" % b)
        print("FONT_COVER FAIL count=%d" % len(bad))
        sys.exit(1)
    print("FONT_COVER PASS")

if __name__ == "__main__":
    main()
