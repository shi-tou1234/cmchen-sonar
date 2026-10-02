# -*- coding: utf-8 -*-
"""完整截「系统架构」弹层：<port> <token> <cdp> <out.png>
应用里这张卡被 CSS 限高 min(88vh,780px) 且可滚动，直接截永远只有上半截。
这里把视口拉高、并临时把卡片的 max-height 解除（只影响截图，页面内容一字不改），
再按卡片真实包围盒裁剪，得到内容完整的整卡图。
"""
import base64
import json
import os
import sys
import time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__))))
import uitest_cdp as U  # noqa: E402

port, token, cdp, out = sys.argv[1:5]

lst = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/list" % cdp, timeout=5))
page = [x for x in lst if x.get("type") == "page"][0]
ws = U.WS(page["webSocketDebuggerUrl"])
ws.cmd("Runtime.enable")
ws.cmd("Page.enable")
# 视口够高：卡片解除限高后要能一次性画全（内容约 2600px）
ws.cmd("Emulation.setDeviceMetricsOverride",
       {"width": 1000, "height": 3600, "deviceScaleFactor": 1.5, "mobile": False})
ws.cmd("Page.navigate", {"url": "http://127.0.0.1:%s/?t=%s" % (port, token)})
time.sleep(5)

ws.cmd("Runtime.evaluate",
       {"expression": "var b=document.querySelector('#tut-close'); if(b) b.click(); 'tut-closed'",
        "returnByValue": True})
time.sleep(1.2)
# 打开系统架构弹层
ws.cmd("Runtime.evaluate",
       {"expression": "document.querySelector('#arch-btn').click(); 'arch-open'",
        "returnByValue": True})
time.sleep(2.0)
# 解除限高（截图专用；不做这一步只能截到前 780px）
r = ws.cmd("Runtime.evaluate",
           {"expression": """
var card = document.querySelector('.arch-card');
card.style.maxHeight = 'none';
card.style.overflow = 'visible';
var cr = card.getBoundingClientRect();
var steps = document.querySelectorAll('.arch-steps');
var h4s = document.querySelectorAll('.arch-body h4');
var chips = document.querySelector('.arch-chips');
var dsTop = h4s[2].getBoundingClientRect().top;      // 「关键数据结构与算法」
var buildTop = h4s[3].getBoundingClientRect().top;   // 「构建与验收」
JSON.stringify({
  full: [cr.left, cr.top, cr.width, cr.height],
  layers: [cr.left, cr.top, cr.width, (steps[steps.length - 1].getBoundingClientRect().bottom - cr.top) + 18],
  ds: [cr.left, dsTop - 16, cr.width, (buildTop - dsTop) + 6],
  chipsH: chips.getBoundingClientRect().height
});
""", "returnByValue": True})
info = json.loads(r["result"]["result"]["value"])
print("boxes:", {k: [round(x) for x in v] for k, v in info.items() if k != "chipsH"})
time.sleep(0.6)

outdir = os.path.dirname(os.path.abspath(out))
os.makedirs(outdir, exist_ok=True)
for name, box in (("07_arch_full.png", info["full"]),
                  ("app_arch_layers.png", info["layers"]),
                  ("app_arch_ds.png", info["ds"])):
    x, y, w, h = box
    shot = ws.cmd("Page.captureScreenshot",
                  {"format": "png",
                   "clip": {"x": x, "y": y, "width": w, "height": h, "scale": 1.5},
                   "captureBeyondViewport": True})
    path = os.path.join(outdir, name)
    with open(path, "wb") as f:
        f.write(base64.b64decode(shot["result"]["data"]))
    print("已截: %-22s %4dx%-5d %.1f KB" % (name, w * 1.5, h * 1.5, os.path.getsize(path) / 1024))
try:
    ver = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/version" % cdp, timeout=5))
    U.WS(ver["webSocketDebuggerUrl"]).cmd("Browser.close")
except Exception:
    pass
print("DONE")
