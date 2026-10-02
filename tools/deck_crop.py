# -*- coding: utf-8 -*-
"""把 assets/deck_shots 的整屏截图裁成 PPT 可用的素材，输出到 PPT 工程的 images/。
裁剪坐标按 CSS px 写（截图是 deviceScaleFactor=2，脚本里自动 ×2）；每张裁完缩到指定宽度。"""
import os
from PIL import Image

SRC = "assets/deck_shots"
DST = "projects/sonar_defense_20261002/images"
os.makedirs(DST, exist_ok=True)
S = 2  # deviceScaleFactor

# (源文件, 输出名, 裁剪框 CSS px (l,t,r,b), 目标宽度)
JOBS = [
    ("01_overview.png", "app_overview.png", (60, 25, 1300, 700), 1400),
    ("02_tiers.png",    "app_tiers.png",    (330, 120, 1300, 1000), 1200),
    ("03_treemap.png",  "app_treemap.png",  (330, 120, 1300, 1000), 1200),
    ("04_dups.png",     "app_dups.png",     (330, 120, 1300, 1000), 1100),
    ("06_arch.png",     "app_arch.png",     (325, 110, 1105, 965), 1000),
]

for src, out, (l, t, r, b), w in JOBS:
    im = Image.open(os.path.join(SRC, src)).convert("RGB")
    im = im.crop((l * S, t * S, r * S, b * S))
    if im.width > w:
        h = round(im.height * w / im.width)
        im = im.resize((w, h), Image.LANCZOS)
    path = os.path.join(DST, out)
    im.save(path, "PNG", optimize=True)
    print("%-18s %4dx%-5d %6.1f KB" % (out, im.width, im.height, os.path.getsize(path) / 1024))
