# -*- coding: utf-8 -*-
"""给答辩 PPT 批量截屏：<port> <token> <cdp> <outdir>
截 01 总览 / 02 清理建议 / 03 空间地图 / 04 重复文件 / 05 回收站 / 系统架构 六张图。
复用 uitest_cdp 的 CDP 客户端；窗口 1440×1000，只截主内容区（左栏目录栏保留，它是产品识别的一部分）。"""
import base64
import json
import os
import sys
import time
import urllib.request

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__))))
import uitest_cdp as U  # noqa: E402

port, token, cdp, outdir = sys.argv[1:5]
os.makedirs(outdir, exist_ok=True)

lst = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/list" % cdp, timeout=5))
page = [x for x in lst if x.get("type") == "page"][0]
ws = U.WS(page["webSocketDebuggerUrl"])
ws.cmd("Runtime.enable")
ws.cmd("Page.enable")
ws.cmd("Emulation.setDeviceMetricsOverride",
       {"width": 1400, "height": 1000, "deviceScaleFactor": 2, "mobile": False})
ws.cmd("Page.navigate", {"url": "http://127.0.0.1:%s/?t=%s" % (port, token)})
time.sleep(5)
# 首次打开会弹新手教程浮层。注意：页面一卸载就会给服务端发告别信把它带走，
# 所以这里不能二次跳转，只能像用户那样点 ✕ 关掉浮层。
ws.cmd("Runtime.evaluate",
       {"expression": "var b=document.querySelector('#tut-close'); if(b) b.click(); 'tut-closed'",
        "returnByValue": True})
time.sleep(1.2)


def click(sel, wait=1.6):
    ws.cmd("Runtime.evaluate",
           {"expression": "document.querySelector(%s).click()" % json.dumps(sel),
            "returnByValue": True})
    time.sleep(wait)


def shot(name):
    r = ws.cmd("Page.captureScreenshot", {"format": "png"})
    path = os.path.join(outdir, name)
    with open(path, "wb") as f:
        f.write(base64.b64decode(r["result"]["data"]))
    print("shot ->", path)


# 00 开始体检（首屏，带新手教程入口）
shot("00_home.png")
for panel, name in [("overview", "01_overview.png"),
                    ("tiers", "02_tiers.png"),
                    ("treemap", "03_treemap.png"),
                    ("dups", "04_dups.png"),
                    ("recycle", "05_recycle.png")]:
    click('#nav .nav-item[data-panel="%s"]' % panel)
    shot(name)
# 系统架构浮层（分层 / 数据流 / 线程 / 红线）
click("#arch-btn", 2.0)
shot("06_arch.png")

try:
    ver = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/version" % cdp, timeout=5))
    U.WS(ver["webSocketDebuggerUrl"]).cmd("Browser.close")
except Exception:
    pass
print("DONE")
