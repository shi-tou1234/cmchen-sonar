#!/usr/bin/env python3
"""把一张方形应用图（白底圆角）加工成整套图标资源：
  web/favicon.png（64）  web/brand.png（128，页眉徽标）  assets/app_256.png（256）  assets/app.ico（多尺寸）
做法：先按非白像素裁到图标本体，再按本体自带的圆角半径做抗锯齿圆角遮罩（把白底切掉）。
用法: python tools/make_icons.py <源图>
"""
import sys, pathlib
from PIL import Image, ImageDraw

ROOT = pathlib.Path(__file__).resolve().parent.parent
SRC = pathlib.Path(sys.argv[1] if len(sys.argv) > 1 else r"E:\ChatGPT Image 2026年9月19日 14_45_21.png")

im = Image.open(SRC).convert("RGBA")
W, H = im.size

# 1) 找图标本体：非白像素的外接框（白底留边会被切掉）
px = im.load()
WHITE = 246  # 近白阈值：抗锯齿边缘仍算白


def is_white(p):
    return p[0] >= WHITE and p[1] >= WHITE and p[2] >= WHITE


top = next((y for y in range(H) if any(not is_white(px[x, y]) for x in range(0, W, 2))), 0)
bottom = next((y for y in range(H - 1, -1, -1) if any(not is_white(px[x, y]) for x in range(0, W, 2))), H - 1)
left = next((x for x in range(W) if any(not is_white(px[x, y]) for y in range(0, H, 2))), 0)
right = next((x for x in range(W - 1, -1, -1) if any(not is_white(px[x, y]) for y in range(0, H, 2))), W - 1)
box = im.crop((left, top, right + 1, bottom + 1))
side = min(box.size)
box = box.crop((0, 0, side, side)) if box.size[0] != box.size[1] else box

# 2) 量本体自带的圆角半径：顶行最左边的非白像素 x 即半径（圆角矩形的上边从 x=r 开始）
bw = box.load()
r = 0
for x in range(side):
    if not is_white(bw[x, 0]) and not is_white(bw[x, 1]):
        r = x
        break
if r <= 0 or r > side // 2:
    r = int(side * 0.22)  # 量不出来就按常见比例兜底
print(f"source {W}x{H} -> icon {side}x{side}, corner radius {r}")

# 3) 抗锯齿圆角遮罩（4 倍超采样再缩回来，边缘才不会有锯齿）
SS = 4
mask = Image.new("L", (side * SS, side * SS), 0)
ImageDraw.Draw(mask).rounded_rectangle([0, 0, side * SS - 1, side * SS - 1], radius=r * SS, fill=255)
mask = mask.resize((side, side), Image.LANCZOS)
box.putalpha(mask)


def out(size, path):
    img = box.resize((size, size), Image.LANCZOS)
    img.save(ROOT / path, "PNG", optimize=True)
    print(f"  {path}  {size}x{size}  {(ROOT / path).stat().st_size} bytes")
    return img


out(64, "web/favicon.png")
out(128, "web/brand.png")
ico256 = out(256, "assets/app_256.png")

# 4) 多尺寸 ICO：Windows 会按显示场景自己挑最合适的一档
sizes = [16, 24, 32, 48, 64, 128, 256]
ico256.save(ROOT / "assets/app.ico", format="ICO", sizes=[(s, s) for s in sizes])
print(f"  assets/app.ico  {sizes}  {(ROOT / 'assets/app.ico').stat().st_size} bytes")
