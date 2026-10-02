# -*- coding: utf-8 -*-
"""给全稿文本补 data-pptx-frame：用真实字体度量（PIL + msyh/consola）算每行宽度，
   按行宽给足文本框，避免"按框宽折行/裁剪"的阅读器把中文挤断。
   anchor=start 左对齐、middle 居中、end 右对齐，保证文字位置与原来一致。"""
import os
import re
from PIL import ImageFont

FONTS = {
    ("yahei", "normal"): r"C:\Windows\Fonts\msyh.ttc",
    ("yahei", "bold"): r"C:\Windows\Fonts\msyhbd.ttc",
    ("mono", "normal"): r"C:\Windows\Fonts\consola.ttf",
    ("mono", "bold"): r"C:\Windows\Fonts\consolab.ttf",
}
_cache = {}


def font_for(mono, bold, size):
    key = ("mono" if mono else "yahei", "bold" if bold else "normal", round(size))
    if key not in _cache:
        _cache[key] = ImageFont.truetype(FONTS[key[:2]], key[2])
    return _cache[key]


def attr(a, k):
    m = re.search(r'%s="([^"]*)"' % k, a)
    return m.group(1) if m else None


def measure(text, mono, bold, size):
    f = font_for(mono, bold, size)
    return f.getlength(text)


def parse(lines_body, base_attrs):
    """返回 [(text, dy, attrs_merged)]，attrs_merged 是该行生效的属性集。"""
    out = []
    base = dict((k, attr(base_attrs, k)) for k in
                ("font-size", "font-weight", "style", "fill", "text-anchor"))
    direct = lines_body.split("<tspan", 1)[0]
    if direct.strip():
        out.append((direct.strip(), 0.0, base))
    for m in re.finditer(r'<tspan ([^>]*)>(.*?)</tspan>', lines_body, re.S):
        ta, tt = m.groups()
        merged = dict(base)
        for k in merged:
            v = attr(ta, k)
            if v is not None:
                merged[k] = v
        out.append((tt.strip(), float(attr(ta, "dy") or 0), merged))
    return out


changed_files = []
for f in sorted(os.listdir(".")):
    if not f.endswith(".svg"):
        continue
    s = open(f, encoding="utf-8").read()
    out, pos, n = [], 0, 0
    for m in re.finditer(r'(?P<indent>[ \t]*)<text (?P<attrs>[^>]*)>(?P<body>.*?)</text>', s, re.S):
        a, body = m.group("attrs"), m.group("body")
        x = float(attr(a, "x"))
        y = float(attr(a, "y") or 0)
        anchor = (attr(a, "text-anchor") or "start").lower()
        lines = parse(body, a)
        if not lines:
            continue
        ys, widths, sizes = [y], [], []
        for i, (t, dy, at) in enumerate(lines):
            if i:
                ys.append(ys[-1] + dy)
            fs = float(at.get("font-size") or attr(a, "font-size") or 19)
            mono = "Consolas" in (at.get("style") or attr(a, "style") or "")
            bold = (at.get("font-weight") or "") in ("bold", "700", "800", "900")
            widths.append(measure(t, mono, bold, fs))
            sizes.append(fs)
        w = max(widths) * 1.08 + 40
        h = (ys[-1] - ys[0]) + 1.7 * max(sizes) + 18
        if anchor == "middle":
            fx = x - w / 2
        elif anchor == "end":
            fx = x + 10 - w
        else:
            fx = x - 12
        fy = ys[0] - 1.45 * sizes[0]
        newa = re.sub(r'\s*data-pptx-frame="[^"]*"', "", a)
        newa = '%s data-pptx-frame="%d %d %d %d"' % (newa, round(fx), round(fy), round(w), round(h))
        out.append(s[pos:m.start()])
        out.append("%s<text %s>%s</text>" % (m.group("indent"), newa, body))
        pos = m.end()
        n += 1
    out.append(s[pos:])
    if n:
        open(f, "w", encoding="utf-8").write("".join(out))
        changed_files.append("%-22s %d 个文本框" % (f, n))
print("\n".join(changed_files))
print("共 %d 个文件" % len(changed_files))
