#!/usr/bin/env python3
"""把 web/ 三件套生成为 src/webassets.c（C 字节数组），让单个 exe 自带界面。
用法: python tools/embed_assets.py   （build.bat 在有 python 时自动重生成；产物随 git 提交）"""
import io, pathlib, gzip

ROOT = pathlib.Path(__file__).resolve().parent.parent
WEB = ROOT / "web"
OUT = ROOT / "src" / "webassets.c"
FILES = [("index.html", "ds_web_index"), ("style.css", "ds_web_style"), ("app.js", "ds_web_app"), ("favicon.png", "ds_web_favicon")]

def c_array(data: bytes) -> str:
    out = []
    for i in range(0, len(data), 16):
        chunk = data[i:i+16]
        out.append("  " + " ".join(f"0x{b:02X}," for b in chunk))
    return "\n".join(out)

parts = [
    "/* 自动生成：python tools/embed_assets.py —— 请勿手改；源头在 web/ 三件套。 */",
    '#include "webassets.h"',
    "#include <stddef.h>",
    "",
]
emits = []
for fname, sym in FILES:
    raw = (WEB / fname).read_bytes()
    data = gzip.compress(raw, 9, mtime=0)   # 以 gzip 存储，exe 里不再有明文界面代码；服务时带 Content-Encoding: gzip
    print(f"  embed {fname} {len(raw)} -> gzip {len(data)} bytes")
    parts.append(f"static const unsigned char {sym}_data[] = {{\n{c_array(data)}\n}};\n")
    emits.append(f'  {{ "/{fname}", {sym}_data, sizeof({sym}_data) - 1 }},')
parts.append("const WebAsset ds_web_assets[] = {\n" + "\n".join(emits) + "\n  { NULL, NULL, 0 },\n};\n")
OUT.write_text("\n".join(parts), encoding="utf-8", newline="\n")
print(f"written {OUT}")
