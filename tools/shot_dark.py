# -*- coding: utf-8 -*-
"""深色模式截图：先点一下主题按钮（切到另一个主题），再截目标栏目。
   用法: python tools/shot_dark.py <port> <token> <cdp> <panel-id> <out.png>"""
import base64
import json
import sys
import time
import urllib.request

sys.path.insert(0, "tools")
import uitest_cdp as U  # noqa: E402

port, token, cdp, panel, out = sys.argv[1:6]
lst = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/list" % cdp, timeout=3))
t = [x for x in lst if x.get("type") == "page"][0]
ws = U.WS(t["webSocketDebuggerUrl"])
ws.cmd("Runtime.enable")
ws.cmd("Page.enable")
ws.cmd("Emulation.setDeviceMetricsOverride",
       {"width": 1180, "height": 940, "deviceScaleFactor": 1, "mobile": False})
ws.cmd("Page.navigate", {"url": "http://127.0.0.1:%s/?t=%s" % (port, token)})
time.sleep(4)
ws.cmd("Runtime.evaluate",
       {"expression": "document.querySelector('#nav .nav-item[data-panel=\"%s\"]').click()" % panel,
        "returnByValue": True})
time.sleep(1.2)
r = ws.cmd("Runtime.evaluate",
           {"expression": "document.querySelector('#theme-btn').click(); "
                          "'theme=' + document.documentElement.getAttribute('data-theme')",
            "returnByValue": True})
print(" ", r.get("result", {}).get("result", {}).get("value"))
time.sleep(1.0)
# 点到深色为止（这台 headless 的初始偏好不定，别截错主题）
for _ in range(3):
    q = ws.cmd("Runtime.evaluate",
               {"expression": "document.documentElement.getAttribute('data-theme')",
                "returnByValue": True})
    if q.get("result", {}).get("result", {}).get("value") == "dark":
        break
    ws.cmd("Runtime.evaluate",
           {"expression": "document.querySelector('#theme-btn').click()", "returnByValue": True})
    time.sleep(1.0)
shot = ws.cmd("Page.captureScreenshot", {"format": "png"})
open(out, "wb").write(base64.b64decode(shot["result"]["data"]))
print("已截图", out)
try:
    ver = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/version" % cdp, timeout=3))
    U.WS(ver["webSocketDebuggerUrl"]).cmd("Browser.close")
except Exception:
    pass
