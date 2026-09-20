# -*- coding: utf-8 -*-
"""给某个栏目截图：python shot_panel.py <port> <token> <cdp> <panel-id> <out.png>"""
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
time.sleep(1.4)
shot = ws.cmd("Page.captureScreenshot", {"format": "png"})
open(out, "wb").write(base64.b64decode(shot["result"]["data"]))
print("已截图", out)
try:
    ver = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/version" % cdp, timeout=3))
    U.WS(ver["webSocketDebuggerUrl"]).cmd("Browser.close")
except Exception:
    pass
