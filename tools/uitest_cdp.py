#!/usr/bin/env python3
"""真点一遍删除按钮（CDP 直连 headless Edge，零第三方依赖，只用标准库）。

为什么要这个：curl 打接口只能证明后端对，证明不了"用户点按钮会发生什么"。
删除按钮历史上出过两次"点了没反应"，全都在前端——所以必须真点。

用法: python tools/uitest_cdp.py <port> <token> [cdp_port]
前置: 服务已起（--root 指向一个含可删内容的目录），Edge 已带 --remote-debugging-port 启动
验收口径: 按钮拉栓 → 二次点击 → 行标掉 + 成功回执 + 被顺带清掉的子行也要标掉；收尾用 Browser.close，
         不去 taskkill 整片 msedge（那会把用户自己开着的浏览器窗口一起关掉）
"""
import base64, json, os, socket, struct, sys, time, urllib.request

PAGE_TIMEOUT = 120   # 页面脚本最多等 15s（下面循环），读完还有余量


class WS:
    def __init__(self, url, timeout=PAGE_TIMEOUT):
        rest = url[5:]
        hostport, path = rest.split("/", 1)
        host, port = hostport.split(":")
        self.s = socket.create_connection((host, int(port)), timeout=timeout)
        key = base64.b64encode(os.urandom(16)).decode()
        req = ("GET /%s HTTP/1.1\r\nHost: %s\r\nUpgrade: websocket\r\n"
               "Connection: Upgrade\r\nSec-WebSocket-Key: %s\r\n"
               "Sec-WebSocket-Version: 13\r\n\r\n" % (path, hostport, key))
        self.s.sendall(req.encode())
        buf = b""
        while b"\r\n\r\n" not in buf:
            buf += self.s.recv(4096)
        head, self.buf = buf.split(b"\r\n\r\n", 1)
        assert b"101" in head.split(b"\r\n")[0], head[:200]
        self.msgid = 0

    def _exact(self, n):
        while len(self.buf) < n:
            chunk = self.s.recv(65536)
            if not chunk:
                raise EOFError("socket closed")
            self.buf += chunk
        out, self.buf = self.buf[:n], self.buf[n:]
        return out

    def send(self, obj):
        data = json.dumps(obj).encode()
        ln = len(data)
        hdr = bytearray([0x81])
        if ln < 126:
            hdr.append(0x80 | ln)
        elif ln < 65536:
            hdr.append(0x80 | 126); hdr += struct.pack(">H", ln)
        else:
            hdr.append(0x80 | 127); hdr += struct.pack(">Q", ln)
        mask = os.urandom(4)
        hdr += mask
        self.s.sendall(bytes(hdr) + bytes(b ^ mask[i % 4] for i, b in enumerate(data)))

    def recv(self):
        b0, b1 = self._exact(2)
        opcode, ln = b0 & 0x0F, b1 & 0x7F
        if ln == 126:
            ln = struct.unpack(">H", self._exact(2))[0]
        elif ln == 127:
            ln = struct.unpack(">Q", self._exact(8))[0]
        payload = self._exact(ln) if ln else b""
        if opcode == 0x8:
            raise EOFError("closed by peer")
        if opcode == 0x9:
            self.s.sendall(bytes([0x8A, 0x80]) + os.urandom(4))
            return None
        return payload.decode("utf-8", "replace")

    def cmd(self, method, params=None):
        self.msgid += 1
        self.send({"id": self.msgid, "method": method, "params": params or {}})
        while True:
            msg = self.recv()
            if msg is None:
                continue
            o = json.loads(msg)
            if o.get("id") == self.msgid:
                return o


DRIVE_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const out = { steps: [] };
  for (let i = 0; i < 60 && !document.querySelector("#tier-green .tier-item"); i++) await sleep(250);
  const card = document.querySelector("#tier-green .tier-item");
  if (!card) return JSON.stringify({ fail: "没有绿灯卡", title: document.title, cards: [...document.querySelectorAll("main .card")].map(c => c.id + (c.classList.contains("hidden") ? "(hidden)" : "")) });
  if (!card.open) { card.querySelector("summary").click(); await sleep(250); }
  const row = card.querySelector(".sub-row[data-path]");
  if (!row) return JSON.stringify({ fail: "卡里没有可处理的位置", title: document.title });
  out.target = row.dataset.path;
  const btn = row.querySelector("button");
  if (!btn) return JSON.stringify({ fail: "这一行没有按钮", title: document.title });
  out.btnBefore = btn.textContent.trim();
  btn.click();                                  // 第一下：按钮自己变成"再点一次确认"
  await sleep(80);
  out.armedLabel = btn.textContent.trim();
  out.armedClass = btn.classList.contains("armed");
  btn.click();                                  // 第二下：真删
  await sleep(1800);
  out.rowDone = row.classList.contains("done");
  out.chip = (row.querySelector(".act-done") || {}).textContent || null;
  out.swept = [...document.querySelectorAll(".act-done.swept")].map(e => e.textContent);
  out.toasts = [...document.querySelectorAll(".toast")].map(t => t.className.replace("toast ", "") + " :: " + t.textContent.trim().slice(0, 60));
  out.title = document.title;
  return JSON.stringify(out);
})()
"""


def main():
    app_mode = "--app-mode" in sys.argv
    pos = [a for a in sys.argv[1:] if not a.startswith("--")]
    port, token = (pos[0], pos[1]) if len(pos) >= 2 else ("", "")
    cdp_port = pos[2] if len(pos) > 2 else "9333"
    for _ in range(60):
        try:
            lst = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/list" % cdp_port, timeout=2))
            targets = [t for t in lst if t.get("type") == "page"]
            if targets:
                break
        except Exception:
            pass
        time.sleep(0.5)
    else:
        print("UITEST_FAIL 连不上调试端口")
        return 1
    ws = WS(targets[0]["webSocketDebuggerUrl"])
    ws.cmd("Runtime.enable")
    ws.cmd("Page.enable")
    ws.cmd("Emulation.setDeviceMetricsOverride", {"width": 1180, "height": 900, "deviceScaleFactor": 1, "mobile": False})
    if app_mode:
        # 应用窗口里那个页面已经在跑了：不导航，直接驱动它
        print("（应用模式：直接驱动应用窗口里已加载的页面）")
        time.sleep(2)
    else:
        # 先导航到应用页（带令牌），等加载完
        url = "http://127.0.0.1:%s/?t=%s" % (port, token)
        ws.cmd("Page.navigate", {"url": url})
        time.sleep(2.5)
    res = ws.cmd("Runtime.evaluate", {"expression": DRIVE_JS, "awaitPromise": True, "returnByValue": True})
    val = res.get("result", {}).get("result", {}).get("value")
    if not val:
        print("UITEST_FAIL 脚本没返回:", json.dumps(res)[:400])
        return 1
    data = json.loads(val)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    ok = (data.get("armedLabel") == "再点一次确认" and data.get("armedClass") is True
          and data.get("rowDone") is True and data.get("chip")
          and any(t.startswith("ok") for t in data.get("toasts", []))
          and data.get("swept")
          and not str(data.get("title", "")).startswith("ERR:"))
    try:
        shot = ws.cmd("Page.captureScreenshot", {"format": "png", "captureBeyondViewport": False})
        b64 = shot.get("result", {}).get("data")
        if b64:
            with open("build/uitest_shot.png", "wb") as f:
                f.write(base64.b64decode(b64))
            print("现场截图: build/uitest_shot.png")
    except Exception as e:
        print("截图跳过:", e)

    # 干净收尾：让浏览器自己退出，别去 taskkill 整片 msedge（会误伤用户开着的窗口）
    try:
        ver = json.load(urllib.request.urlopen("http://127.0.0.1:%s/json/version" % cdp_port, timeout=3))
        bws = WS(ver["webSocketDebuggerUrl"])
        bws.cmd("Browser.close")
    except Exception:
        pass
    print("UITEST_PASS" if ok else "UITEST_FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
