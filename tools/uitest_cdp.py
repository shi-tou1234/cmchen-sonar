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
        if hostport.startswith("["):          # ws://[::1]:port/… 形式的 IPv6 字面量
            host, rest2 = hostport[1:].split("]", 1)
            port = rest2.lstrip(":")
        else:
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


# 目录栏：一次只显示一个栏目，点哪一项就显示哪一栏；没解锁的栏目点了必须"有反应"（提示+带到入口），
# 不许出现"点了没反应"。这条是布局改动后的主断言——栏目错位、两份内容同时显示都会被抓到。
NAV_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const vis = () => [...document.querySelectorAll("main .panel")].filter(p => getComputedStyle(p).display !== "none").map(p => p.id);
  const out = { sweep: [] };
  for (let i = 0; i < 80 && !document.querySelector("#nav .nav-item.cur"); i++) await sleep(250);
  const items = [...document.querySelectorAll("#nav .nav-item")];
  out.items = items.length;
  if (items.length < 6) { out.fail = "目录栏项数不对（" + items.length + "）"; return JSON.stringify(out); }
  for (const b of items) {
    if (b.classList.contains("wait") || b.classList.contains("hidden")) continue;
    b.click();
    await sleep(220);
    const v = vis();
    const cur = document.querySelector("#nav .nav-item.cur");
    const no = ((b.querySelector(".no") || {}).textContent || "").trim();
    const pane = document.querySelector("#" + b.dataset.panel);
    const paneNo = ((pane && pane.querySelector(".kicker .no") || {}).textContent || "").trim();
    if (v.length !== 1) out.sweep.push(b.dataset.panel + "→可见" + v.length + "栏");
    else if (v[0] !== b.dataset.panel) out.sweep.push(b.dataset.panel + "→显示成了" + v[0]);
    else if (!cur || cur.dataset.panel !== b.dataset.panel) out.sweep.push(b.dataset.panel + "→高亮没跟上");
    // 编号对拍：目录栏写"02 三盏灯"，点开的那一栏自己也必须写着 02（标签和内容不许错位）
    else if (no && paneNo && no !== paneNo)
      out.sweep.push(b.dataset.panel + "→编号对不上（目录栏写 " + no + "，栏目里写 " + paneNo + "）");
  }
  const wait = [...document.querySelectorAll("#nav .nav-item")].filter(b => b.classList.contains("wait"));
  out.waitItems = wait.map(b => b.dataset.panel);
  // 主题切换（三态 + 圆形揭示）：真点一下要换主题，再点一下要换回来（别留个半截状态影响后面的截图）
  const themeBtn = document.querySelector("#theme-btn");
  const themeOf = () => document.documentElement.getAttribute("data-theme");
  if (!themeBtn) out.sweep.push("没有主题切换按钮");
  else {
    const t0 = themeOf();
    themeBtn.click();
    await sleep(700);
    const t1 = themeOf();
    themeBtn.click();
    await sleep(700);
    out.theme = [t0, t1, themeOf()];
    if (!(t0 && t1 && t1 !== t0 && themeOf() === t0))
      out.sweep.push("主题切换没生效或没还原：" + JSON.stringify(out.theme));
  }

  // 机制断言：主题过渡时"内容区"不能有自己的快照名 —— 有的话它会被从整页快照里拆出来，
  // 表现就是卡片整块变色、而不是跟着圆形揭示一起被扫过（这条是真实反馈修出来的）
  {
    const html = document.documentElement;
    const keep = html.className;
    html.classList.add("ds-vt");
    const page = document.querySelector("main.page");
    const nm = page ? getComputedStyle(page).viewTransitionName : "";
    html.className = keep;
    out.vtNameInTheme = nm;
    if (nm && nm !== "none") out.sweep.push("主题过渡时卡片区还有独立快照名（会整块变色）：" + nm);
  }

  // 计数徽标：报告出来之后目录栏上应该有几项带着数（徽标空了不会影响别的功能，所以必须专门盯）
  out.badges = items.filter(b => ((b.querySelector(".badge") || {}).textContent || "").trim()).length;
  if (out.badges < 4) out.sweep.push("目录栏徽标几乎全是空的（只有 " + out.badges + " 项有数）");

  // 扫描结语：总览顶上那句"本次可清…"必须有内容（它是用户最先看到的一句结论）
  const concl = document.querySelector("#ov-conclusion");
  out.conclusion = concl ? concl.textContent.trim().slice(0, 48) : null;
  if (!concl || !concl.textContent.trim()) out.sweep.push("总览里没有扫描结语（#ov-conclusion 是空的）");
  // 导出：两个按钮要在，导出内容要含关键段落（直接调生成函数断言文本，比等下载靠得住）
  const bmd = document.querySelector("#exp-md"), bcsv = document.querySelector("#exp-csv");
  if (!bmd || !bcsv) out.sweep.push("总览里没有导出按钮");
  else {
    const md = (typeof exportMd === "function" && typeof lastReport === "object" && lastReport) ? exportMd(lastReport) : "";
    const csv = (typeof exportCsv === "function" && lastReport) ? exportCsv(lastReport) : "";
    const mdOK = md.length > 200 && md.indexOf("cmchen Sonar 扫描报告") >= 0 && md.indexOf("三盏灯") >= 0
      && md.indexOf("重复文件") >= 0 && md.indexOf("占地方最大的") >= 0 && md.indexOf("体检数据") >= 0;
    const csvOK = csv.length > 100 && csv.indexOf("区段,项目") >= 0 && csv.split("\n").length >= 5;
    out.exportBytes = [md.length, csv.length];
    if (!mdOK) out.sweep.push("导出的 Markdown 内容不对（缺段落）");
    else if (!csvOK) out.sweep.push("导出的 CSV 内容不对（缺表头/行数不够）");
    else {
      const t0 = document.querySelectorAll(".toast").length;
      bmd.click();
      await sleep(400);
      out.exportToast = document.querySelectorAll(".toast").length > t0;
      if (!out.exportToast) out.sweep.push("点了导出没有回执（下载静默失败用户不会知道）");
    }
  }
  if (wait.length) {
    const t0 = document.querySelectorAll(".toast").length;
    wait[0].click();
    await sleep(320);
    out.waitToast = document.querySelectorAll(".toast").length > t0;
    out.waitLanded = vis();
  }
  const tm = document.querySelector('#nav .nav-item[data-panel="treemap"]');
  if (tm) { tm.click(); await sleep(400); }
  if (out.sweep.length) out.fail = "目录栏有问题：" + out.sweep.join("；");
  else if (wait.length && !out.waitToast) out.fail = "点了没解锁的栏目连提示都没有";
  else if (wait.length && out.waitLanded.length !== 1) out.fail = "点了没解锁的栏目，栏目显示乱了";
  return JSON.stringify(out);
})()
"""

# 真点界面里的扫描按钮（以前这条路径从没被点过：验收一直是服务端 --root 先扫好）。
# 走"自定义 → 扫这个文件夹"最短那条路，断言：进过"扫描进行中"、扫完回到总览、侧栏出现"重新扫描"。
SCAN_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const vis = () => [...document.querySelectorAll("main .panel")].filter(p => getComputedStyle(p).display !== "none").map(p => p.id);
  const out = {};
  out.rescanBefore = !document.querySelector("#side-rescan").classList.contains("hidden");
  let sawLive = 0;   // 小目录扫得飞快，"扫描进行中"一闪而过——用观察器记下来，别靠事后看
  const liveCard = document.querySelector("#progress-card");
  const mo = new MutationObserver(() => { if (!liveCard.classList.contains("hidden")) sawLive++; });
  mo.observe(liveCard, { attributes: true, attributeFilter: ["class"] });
  document.querySelector('#nav .nav-item[data-panel="scan-entry"]').click();
  await sleep(250);
  document.querySelector('[data-mode="custom"]').click();
  await sleep(200);
  const root = (typeof tmRoots !== "undefined" && tmRoots[0]) ? tmRoots[0] : "";
  document.querySelector("#custom-root").value = root;
  out.root = root;
  // 速度/剩余时间是纯函数：喂确定的输入必须出确定的结果（比"等真扫描"靠得住，小目录扫得比轮询还快）
  out.eta = (typeof etaText === "function") ? [
    etaText(500, 1000, 100), etaText(0, 1000, 0), etaText(1000, 1000, 100), etaText(0, 10485760, 2097152),
  ] : null;
  out.speed = (typeof speedSample === "function") ? [
    speedSample(0, 1000, 500, 2000), speedSample(500, 2000, 400, 3000), speedSample(null, null, 100, 100),
  ] : null;
  const etaOK = out.eta && out.eta[0] === "约 100 B/s · 还剩 5 秒" && out.eta[1] === "" && out.eta[2] === ""
    && out.eta[3] === "约 2.0 MiB/s · 还剩 5 秒";
  const spdOK = out.speed && out.speed[0] === 500 && out.speed[1] === -1 && out.speed[2] === -1;
  if (!etaOK || !spdOK) out.fail = "速度/剩余时间的计算不对：" + JSON.stringify({ eta: out.eta, speed: out.speed });
  else if (!document.querySelector("#prog-eta")) out.fail = "扫描舞台上没有剩余时间的位置（#prog-eta）";
  document.querySelector("#custom-go").click();
  await sleep(150);
  out.liveAt150 = vis();
  for (let i = 0; i < 120 && vis().indexOf("overview") < 0; i++) await sleep(200);
  await sleep(400);
  out.sawLive = sawLive > 0 || vis().indexOf("progress-card") >= 0 || out.liveAt150.indexOf("progress-card") >= 0;
  out.after = vis();
  out.rescanAfter = !document.querySelector("#side-rescan").classList.contains("hidden");
  out.title = document.title;
  mo.disconnect();
  if (!out.sawLive) out.fail = "点了扫描之后没进「扫描进行中」这一栏";
  else if (out.after.indexOf("overview") < 0) out.fail = "扫完之后没回到总览";
  else if (!out.rescanAfter) out.fail = "扫完之后侧栏没出现「重新扫描」（扫描没真跑起来）";
  else if (String(out.title).indexOf("ERR:") === 0) out.fail = "扫描过程里前端报错：" + out.title;
  return JSON.stringify(out);
})()
"""

# 空间地图：先真点一遍——扫完之后地图里必须有方块，点文件夹方块必须钻进去（面包屑跟着走）。
# 为什么单独一步：面积/颜色画错了、点了没反应，只有真点一次才发现；截图也留给报告用。
TM_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const out = {};
  const card = document.querySelector("#treemap");
  const cells = () => [...document.querySelectorAll("#tm-svg g.tm-cell")];
  const cur = () => { const e = document.querySelector("#tm-crumbs .crumb.cur"); return e ? e.textContent.trim() : ""; };
  for (let i = 0; i < 80 && !(card && !card.classList.contains("hidden") && cells().length >= 1); i++) await sleep(250);
  // 先像用户那样把"空间地图"这一栏点开（上一次扫描后可能停在别的栏目）
  const navTm = document.querySelector('#nav .nav-item[data-panel="treemap"]');
  if (navTm) { navTm.click(); await sleep(400); }
  out.onTreemap = navTm ? navTm.classList.contains("cur") : null;
  out.cells0 = cells().length;
  if (!card || card.classList.contains("hidden")) { out.fail = "空间地图卡片没出现"; return JSON.stringify(out); }
  if (!out.cells0) { out.fail = "空间地图里一个方块都没有"; return JSON.stringify(out); }
  // 一路点最大的文件夹方块，直到这一层不止一个块（验收用的目录很窄，根下只有一层）
  // 注意：SVG 元素没有 HTMLElement 的 click()，得派发一个真事件——这也更接近用户真点
  const fire = (el) => el.dispatchEvent(new MouseEvent("click", { bubbles: true, cancelable: true, view: window }));
  let clicks = 0, drilled = 0;
  while (clicks < 4) {
    const cs = cells();
    const ds = cs.filter(g => g.dataset.dir === "1");   // 用语义标记找文件夹：颜色会变，角色不会
    if (!ds.length || (clicks > 0 && cs.length >= 2)) break;
    out.clickedName = (ds[0].querySelector("title") || {}).textContent || "";
    const before = cur();
    fire(ds[0]);
    await sleep(700);
    clicks++;
    if (cur() !== before) drilled++;
  }
  out.clicks = clicks;
  out.drilled = drilled;
  out.cells1 = cells().length;
  out.crumb = cur();
  out.badge = (document.querySelector('[data-field="tmcount"]') || {}).textContent || "";
  out.legend = (document.querySelector("#tm-legend") || {}).textContent || "";
  out.navBadge = ((document.querySelector('#nav .nav-item[data-panel="treemap"] .badge') || {}).textContent || "").trim();
  if (!out.navBadge) out.fail = "空间地图这一栏的徽标是空的（总量没上去）";
  if (!clicks) out.fail = "这一层没有可点的文件夹方块";
  else if (!drilled) out.fail = "点了文件夹方块没钻进去（面包屑没动）";
  else if (out.cells1 < 1) out.fail = "钻进去之后一个方块都没有";
  // 悬停：鼠标底下那一块要浮起来、其余退到背景（一屏色块里没重点是最难看的）
  const first = cells()[0];
  if (!out.fail && first) {
    const svg = document.querySelector("#tm-svg");
    first.dispatchEvent(new MouseEvent("mouseenter", { bubbles: false }));
    await sleep(140);
    out.hoverOn = svg.classList.contains("tm-hot") && first.classList.contains("hot");
    first.dispatchEvent(new MouseEvent("mouseleave", { bubbles: false }));
    await sleep(140);
    out.hoverOff = !svg.classList.contains("tm-hot") && !first.classList.contains("hot");
    if (!out.hoverOn) out.fail = "鼠标停在方块上没高亮（悬停没反应）";
    else if (!out.hoverOff) out.fail = "鼠标移开后高亮没退掉";
  }
  // 文件方块：点它应当打开"这一层的清单"（删除按钮都在清单里，地图上没有删除按钮）
  const files = cells().filter(g => g.dataset.dir !== "1" && g.dataset.agg !== "1");
  if (!out.fail && files.length) {
    fire(files[0]);
    await sleep(800);
    const panel = document.querySelector("#browser");
    out.filePanelOpen = !!panel && !panel.classList.contains("hidden");
    out.filePanelRows = document.querySelectorAll("#brow-body tr").length;
    const closeBtn = document.querySelector("#brow-close");
    if (closeBtn) { closeBtn.click(); await sleep(150); }
    out.filePanelClosed = !!panel && panel.classList.contains("hidden");
    if (!out.filePanelOpen || !out.filePanelRows) out.fail = "点文件方块没打开这一层的清单";
    else if (!out.filePanelClosed) out.fail = "清单面板关不掉";
  }
  document.documentElement.style.scrollBehavior = "auto";
  card.scrollIntoView({ block: "center" });
  await sleep(400);
  return JSON.stringify(out);
})()
"""

DRIVE_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const out = { steps: [] };
  // 删除流程要看的"三盏灯"现在是一栏：先像用户那样点开它（栏目没切过去才是真问题）
  const navTiers = document.querySelector('#nav .nav-item[data-panel="tiers"]');
  if (navTiers) { navTiers.click(); await sleep(250); }
  out.navTiers = navTiers ? navTiers.classList.contains("cur") : null;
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


# 重复文件"整组只留一份"：真点两下（拉栓 → 执行），断言组里只剩一份、其余的都被挪走。
# 单独一段是因为：界面验收那份 fixture（build/uitest）里没有重复文件，带重复的那份在接口验收里。
DUP_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const out = {};
  for (let i = 0; i < 80 && !document.querySelector("#dup-body details.tier-item"); i++) await sleep(250);
  const grp = document.querySelector("#dup-body details.tier-item");
  if (!grp) { out.fail = "重复文件栏里没有分组"; return JSON.stringify(out); }
  if (!grp.open) { grp.querySelector("summary").click(); await sleep(200); }
  const rows = [...grp.querySelectorAll(".sub-row")];
  out.members = rows.length;
  out.keepPath = rows[0] ? rows[0].dataset.path : null;
  const bulk = grp.querySelector(".dup-bulk button");
  out.bulkLabel = bulk ? bulk.textContent.trim() : null;
  if (!bulk) { out.fail = "组里没有「整组只留一份」按钮"; return JSON.stringify(out); }
  const t0 = document.querySelectorAll(".toast").length;
  bulk.click();                                   // 第一下：拉栓
  await sleep(150);
  out.armed = bulk.textContent.trim();
  bulk.click();                                   // 第二下：真跑（逐份走后台作业）
  for (let i = 0; i < 150 && grp.querySelectorAll(".sub-row:not(.done)").length > 1; i++) await sleep(400);
  out.doneRows = grp.querySelectorAll(".sub-row.done").length;
  out.leftRows = grp.querySelectorAll(".sub-row:not(.done)").length;
  out.keepKept = rows[0] ? !rows[0].classList.contains("done") : false;
  out.toasts = [...document.querySelectorAll(".toast")].map(t => t.className.replace("toast ", "") + " :: " + t.textContent.trim().slice(0, 70));
  out.newToasts = out.toasts.length - t0;
  if (out.armed !== "再点一次确认") out.fail = "整组按钮没拉栓（该变成再点一次确认）：" + out.armed;
  else if (out.doneRows !== out.members - 1) out.fail = "还剩 " + out.leftRows + " 份没挪走（应只剩 1 份）";
  else if (!out.keepKept) out.fail = "被标记「建议保留」的那份也被挪走了";
  else if (!out.toasts.some(t => t.indexOf("整组处理完") >= 0)) out.fail = "整组做完没给回执";
  return JSON.stringify(out);
})()
"""


# 绿灯"一键清理"：真点两下（拉栓 → 执行），断言整档绿灯都被处理、行标掉、回执弹出。
# 为什么单独一段：单行删除按钮（DRIVE_JS）与重复文件整组（DUP_JS）都有人点过，
# 唯独"一键清完整档绿灯"这条批量路径从没被真点过——批量动作最怕的就是"点了没反应"
# 或者点一次误删：这里两样都盯（拉栓拦住误点、二次点击必须真的逐处跑起来）。
GREEN_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const out = {};
  const navTiers = document.querySelector('#nav .nav-item[data-panel="tiers"]');
  if (navTiers) { navTiers.click(); await sleep(300); }
  // 一键清理按钮挂在 #tier-green 容器上，和各行卡片平级（不是卡片内部）
  for (let i = 0; i < 80 && !document.querySelector("#tier-green .bulk-bar button"); i++) await sleep(250);
  const area = document.querySelector("#tier-green");
  const bulk = area ? area.querySelector(".bulk-bar button") : null;
  if (!area) { out.fail = "没有绿灯区"; return JSON.stringify(out); }
  if (!bulk) { out.fail = "绿灯区里没有「一键清理」按钮"; return JSON.stringify(out); }
  const firstCard = area.querySelector(".tier-item");
  if (firstCard && !firstCard.open) { firstCard.querySelector("summary").click(); await sleep(250); }
  out.bulkLabel = bulk.textContent.trim();
  const rowsOf = () => [...area.querySelectorAll(".sub-row[data-path]")];
  out.rows = rowsOf().length;
  const t0 = document.querySelectorAll(".toast").length;
  bulk.click();                                  // 第一下：拉栓
  await sleep(150);
  out.armedLabel = bulk.textContent.trim();
  out.armedClass = bulk.classList.contains("armed");
  bulk.click();                                  // 第二下：逐处真跑（每处都走后台回收站作业）
  let sawProgress = false;
  for (let i = 0; i < 300; i++) {                // 预算 ~120s：回收站按文件搬，慢机器也够
    await sleep(400);
    if (bulk.textContent.indexOf("清理中") >= 0) sawProgress = true;
    if (sawProgress && !bulk.disabled && bulk.textContent.trim() === out.bulkLabel) break;
  }
  out.sawProgress = sawProgress;
  out.doneRows = area.querySelectorAll(".sub-row.done").length;
  out.leftRows = rowsOf().length - out.doneRows;
  out.toasts = [...document.querySelectorAll(".toast")].map(t => t.className.replace("toast ", "") + " :: " + t.textContent.trim().slice(0, 80));
  out.newToasts = out.toasts.length - t0;
  out.title = document.title;
  if (out.armedLabel !== "再点一次确认") out.fail = "一键清理按钮没拉栓（该变成再点一次确认）：" + out.armedLabel;
  else if (!out.armedClass) out.fail = "拉栓了但按钮没有 armed 样式";
  else if (!out.sawProgress) out.fail = "二次点击后没进「清理中」状态（点了没反应）";
  else if (!out.doneRows) out.fail = "清理完成后一条绿灯行都没标掉";
  else if (!out.toasts.some(t => t.indexOf("绿灯清理完") >= 0)) out.fail = "清理完没给回执";
  else if (String(out.title).indexOf("ERR:") === 0) out.fail = "过程中前端报错：" + out.title;
  return JSON.stringify(out);
})()
"""


# 新手教程：首次打开必须自动弹出，翻得动、关得掉、看完要记住（下次不再弹）。
# 放在所有步骤最前面跑：教程弹层盖着整页，先把它关干净，后面的截图才不会是一张教程卡片。
TUT_JS = r"""
(async () => {
  const sleep = (ms) => new Promise(r => setTimeout(r, ms));
  const out = {};
  const ov = () => document.getElementById("tut-overlay");
  let appeared = false;
  for (let i = 0; i < 48 && !appeared; i++) {   // 预算 12s：应用窗口冷启动 + 页面加载慢时不误报
    if (ov() && !ov().classList.contains("hidden")) appeared = true;
    else await sleep(250);
  }
  out.appeared = appeared;
  if (!appeared) {
    // 没弹就先把现场拍下来：元素在不在、看过没看过、页面是不是新加载的、脚本报没报错——
    // 少一个字段就只能靠猜（第一轮应用窗口红灯就是这么排查的）
    out.fail = "首次打开没弹新手教程（#tut-overlay 没出现）";
    out.diag = {
      href: location.href.slice(0, 100),
      title: document.title,
      has: !!ov(),
      cls: (ov() || {}).className || null,
      hint: !!document.getElementById("tut-replay"),
      tutFn: typeof tutOpen,
      seen: (() => { try { return localStorage.getItem("ds-tut-v1"); } catch (e) { return "ERR"; } })()
    };
    return JSON.stringify(out);
  }
  out.title0 = (document.getElementById("tut-title") || {}).textContent || "";
  if (!out.title0) { out.fail = "教程弹出来了但标题是空的"; return JSON.stringify(out); }
  // 一路点「下一步」翻到最后一屏，再点「开始使用」收掉
  let steps = 0;
  for (let i = 0; i < 12; i++) {
    const next = document.getElementById("tut-next");
    if (!next || !ov() || ov().classList.contains("hidden")) break;
    if (next.textContent.indexOf("开始使用") >= 0) break;
    next.click();
    steps++;
    await sleep(140);
  }
  out.steps = steps;
  const last = document.getElementById("tut-next");
  out.lastLabel = last ? last.textContent.trim() : null;
  if (last && last.textContent.indexOf("开始使用") >= 0) { last.click(); await sleep(250); }
  out.closed = !!(ov() && ov().classList.contains("hidden"));
  try { out.seenFlag = localStorage.getItem("ds-tut-v1"); } catch (e) { out.seenFlag = "ERR"; }
  if (steps < 5) out.fail = "教程翻不到底（只走了 " + steps + " 步）";
  else if (!out.closed) out.fail = "点了「开始使用」教程没关掉";
  else if (out.seenFlag !== "1") out.fail = "看完没记住（localStorage 没标记），下次还会弹";
  return JSON.stringify(out);
})()
"""

# 2026-10-06 二次重排：算法工作台改成**五个栏目**（架构总览 + 四个算法，各占一栏）。
# 上一版"一页到底 + 顶部锚点"的两条病根：锚点按钮没有样式（裸 button）、讲解与动画
# 隔着一整屏滚动。现在浮层里也是主界面那套「目录 + 栏目」：左侧栏目栏互斥切换，
# 每个算法一栏 = 左边常驻讲解 + 右边它自己的演示与逐帧字幕（同屏）。
# 覆盖：打开浮层 → 默认亮「架构总览」、四个算法栏目默认收着 → 每节"讲解"常驻非空 →
# 点栏目按钮真的换内容（总览隐身、算法上屏、按钮点亮）→ 每节点自己的"单步"两次、
# 字幕要推进（树图那节还要真画出新方块）→ 步数计数格式对 → 播放进播放态 →
# 期间零未捕获错误 → 关掉浮层。
ARCH_JS = r"""
(async () => {
  const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
  const out = { fail: null };
  window.__archErr = 0;
  window.addEventListener("error", () => { window.__archErr++; });
  window.addEventListener("unhandledrejection", () => { window.__archErr++; });
  const btn = document.getElementById("arch-btn");
  const ov = document.getElementById("arch-overlay");
  if (!btn || !ov) { out.fail = "架构入口/浮层缺失"; return JSON.stringify(out); }
  btn.click();
  await sleep(420);
  const overview = document.getElementById("arch-pane-ov");
  out.opened = !ov.classList.contains("hidden") && !!overview;
  if (!out.opened) { out.fail = "点了架构按钮没打开工作台"; return JSON.stringify(out); }
  /* 这一条是本轮重排的核心判据：五个栏目由左侧栏目栏**互斥切换**——打开时默认亮
     架构总览、四个算法都收着。哪天又变回"一整面拉到底"，这里当场变红。 */
  const items = Array.prototype.slice.call(document.querySelectorAll("#algo-tabs .rail-item"));
  const secs = Array.prototype.slice.call(document.querySelectorAll("#algo-secs .alg"));
  out.rail = items.length;
  out.defaultPane = overview.classList.contains("active") && overview.offsetHeight > 0 &&
                    secs.every((s) => !s.classList.contains("active"));
  out.sections = secs.map((s) => s.id);
  out.sectionIds = ["alg-scan", "alg-topk", "alg-tm", "alg-dup"].every((k) => !!document.getElementById(k));
  /* 讲解常驻、且是"三段以上"的硬信息（教训/代价/不变量），不是一句漂亮话 */
  out.intro = secs.every((s) => {
    const lead = s.querySelector(".alg-lead");
    return !!lead && lead.textContent.trim().length > 12 && s.querySelectorAll(".alg-fact").length >= 3;
  });
  out.parts = secs.every((s) => !!s.querySelector(".ad-stage") && !!s.querySelector(".ad-side") &&
                                 !!s.querySelector(".ad-ctrl") && !!s.querySelector(".ad-cap"));
  /* 栏目切换是真互斥：点「① 扫描器」，总览隐身、扫描器上屏、按钮点亮 */
  items[1].click(); await sleep(340);
  const scan = document.getElementById("alg-scan");
  out.switched = scan.offsetHeight > 0 && overview.offsetHeight === 0 &&
                 items[1].classList.contains("on") && !items[0].classList.contains("on");
  const caps = [], counters = [];
  let tm0 = 0, tm1 = 0;
  for (let i = 0; i < secs.length; i++) {
    items[i + 1].click(); await sleep(120);
    const s = secs[i];
    const step = s.querySelector(".ad-ctrl").querySelectorAll("button")[2];
    const cap0 = s.querySelector(".ad-cap").textContent;
    step.click(); await sleep(90); step.click(); await sleep(170);
    const cap1 = s.querySelector(".ad-cap").textContent;
    caps.push(cap0.length > 8 && cap1.length > 8 && cap0 !== cap1);
    counters.push(/^\d+ \/ \d+$/.test(s.querySelector(".ad-count").textContent));
    if (i === 2) {
      tm0 = s.querySelector(".ad-stage").querySelectorAll("rect").length;
      step.click(); step.click(); await sleep(240);
      tm1 = s.querySelector(".ad-stage").querySelectorAll("rect").length;
    }
  }
  out.capsAdvance = caps.every(Boolean);
  out.counter = counters.every(Boolean);
  out.tmRects = tm1 > tm0 && tm0 > 0;
  const first = secs[0];
  items[1].click(); await sleep(120);
  const ctrl = first.querySelector(".ad-ctrl");
  const play = ctrl.querySelectorAll("button")[1];
  play.click(); await sleep(1400);
  out.playing = play.textContent.indexOf("暂停") >= 0;
  play.click(); await sleep(120);
  ctrl.querySelectorAll("button")[3].click(); await sleep(150);
  out.errs = window.__archErr;
  document.getElementById("arch-close").click(); await sleep(260);
  out.closed = ov.classList.contains("hidden");
  if (!out.rail || out.rail !== 5) out.fail = "栏目数不是 5（架构 + 四个算法）：" + out.rail;
  else if (!out.defaultPane) out.fail = "打开时默认栏目不是架构总览（或算法栏目没收好）";
  else if (!out.sectionIds || out.sections.length !== 4) out.fail = "四个算法小节不全：" + out.sections.join(",");
  else if (!out.intro) out.fail = "有算法小节缺常驻讲解（.alg-lead / .alg-fact）";
  else if (!out.parts) out.fail = "有算法小节缺舞台/状态检查器/播放条/字幕";
  else if (!out.switched) out.fail = "点栏目按钮没换内容（总览没隐身 / 按钮没点亮）";
  else if (!out.capsAdvance) out.fail = "有演示单步不推进";
  else if (!out.counter) out.fail = "步数计数格式不对";
  else if (!out.tmRects) out.fail = "树图单步没画出新方块";
  else if (!out.playing) out.fail = "播放没进播放态";
  else if (out.errs) out.fail = "演示期间前端有未捕获错误 " + out.errs;
  else if (!out.closed) out.fail = "架构浮层没关掉";
  return JSON.stringify(out);
})()
"""


def main():
    app_mode = "--app-mode" in sys.argv
    pos = [a for a in sys.argv[1:] if not a.startswith("--")]
    port, token = (pos[0], pos[1]) if len(pos) >= 2 else ("", "")
    cdp_port = pos[2] if len(pos) > 2 else "9333"
    last_err = None
    for _ in range(240):   # 冷跑的浏览器首次起调试口可能很慢：预算从 30s 提到 120s
        try:
            # localhost 让 getaddrinfo 把 127.0.0.1 和 ::1 都试一遍：
            # 调试口若只绑了 IPv6（部分 Edge 版本如此），写死 127.0.0.1 会连不上
            lst = json.load(urllib.request.urlopen("http://localhost:%s/json/list" % cdp_port, timeout=2))
            targets = [t for t in lst if t.get("type") == "page"]
            last_err = None
            if targets:
                break
        except Exception as e:
            last_err = e
        time.sleep(0.5)
    else:
        print("UITEST_FAIL 连不上调试端口 port=%s last_err=%r" % (cdp_port, last_err))
        return 1
    # HTTP 通了不等于稳了：浏览器进程可能在 /json/list 和 WebSocket 之间重启过一次
    # （全套验收连跑时实测撞到过：HTTP OK、WS ConnectionRefused）。重连时重新拉一遍
    # 页面清单再连，10 次 × 1s；始终连不上按"调试口不可用"报，带同一个可判别的短语。
    ws = None
    for attempt in range(10):
        try:
            ws = WS(targets[0]["webSocketDebuggerUrl"])
            ws.cmd("Runtime.enable")
            break
        except Exception as e:
            last_err = e
            ws = None
            time.sleep(1)
            try:
                lst = json.load(urllib.request.urlopen("http://localhost:%s/json/list" % cdp_port, timeout=2))
                targets = [t for t in lst if t.get("type") == "page"]
                if not targets:
                    break
            except Exception as e2:
                last_err = e2
    if ws is None:
        print("UITEST_FAIL 连不上调试端口(WS) port=%s last_err=%r" % (cdp_port, last_err))
        return 1
    ws.cmd("Page.enable")
    ws.cmd("Emulation.setDeviceMetricsOverride", {"width": 1180, "height": 900, "deviceScaleFactor": 1, "mobile": False})
    if "--dup-check" in sys.argv:
        # 重复文件"整组只留一份"专用：点两下 → 断言只剩一份
        url = "http://127.0.0.1:%s/?t=%s" % (port, token)
        ws.cmd("Page.navigate", {"url": url})
        time.sleep(3)
        # 首次教程先关掉（这条分支不断言教程本身——主流程的 TUT_JS 负责；这里只负责清场）
        try:
            ws.cmd("Runtime.evaluate", {"expression": TUT_JS, "awaitPromise": True, "returnByValue": True})
        except Exception:
            pass
        r = ws.cmd("Runtime.evaluate", {"expression": DUP_JS, "awaitPromise": True, "returnByValue": True})
        v = r.get("result", {}).get("result", {}).get("value")
        if not v:
            print("整组脚本异常:", json.dumps(r.get("result", {}).get("exceptionDetails", r), ensure_ascii=False)[:600])
        d = json.loads(v) if v else {"fail": "脚本没返回"}
        print("--- 重复文件整组 ---")
        print(json.dumps(d, ensure_ascii=False, indent=2))
        ok = not d.get("fail")
        try:
            ver = json.load(urllib.request.urlopen("http://localhost:%s/json/version" % cdp_port, timeout=3))
            WS(ver["webSocketDebuggerUrl"]).cmd("Browser.close")
        except Exception:
            pass
        print("UITEST_PASS" if ok else "UITEST_FAIL")
        return 0 if ok else 1
    if "--green-check" in sys.argv:
        # 绿灯"一键清理"专用：点两下 → 断言整档标掉 + 回执
        url = "http://127.0.0.1:%s/?t=%s" % (port, token)
        ws.cmd("Page.navigate", {"url": url})
        time.sleep(3)
        # 首次教程先关掉（这条分支不断言教程本身——主流程的 TUT_JS 负责；这里只负责清场）
        try:
            ws.cmd("Runtime.evaluate", {"expression": TUT_JS, "awaitPromise": True, "returnByValue": True})
        except Exception:
            pass
        r = ws.cmd("Runtime.evaluate", {"expression": GREEN_JS, "awaitPromise": True, "returnByValue": True})
        v = r.get("result", {}).get("result", {}).get("value")
        if not v:
            print("绿灯一键清理脚本异常:", json.dumps(r.get("result", {}).get("exceptionDetails", r), ensure_ascii=False)[:600])
        d = json.loads(v) if v else {"fail": "脚本没返回"}
        print("--- 绿灯一键清理 ---")
        print(json.dumps(d, ensure_ascii=False, indent=2))
        ok = not d.get("fail")
        try:
            ver = json.load(urllib.request.urlopen("http://localhost:%s/json/version" % cdp_port, timeout=3))
            WS(ver["webSocketDebuggerUrl"]).cmd("Browser.close")
        except Exception:
            pass
        print("UITEST_PASS" if ok else "UITEST_FAIL")
        return 0 if ok else 1
    if app_mode:
        # 应用窗口里那个页面已经在跑了：不导航，直接驱动它
        print("（应用模式：直接驱动应用窗口里已加载的页面）")
        time.sleep(2)
    else:
        # 先导航到应用页（带令牌），等加载完
        url = "http://127.0.0.1:%s/?t=%s" % (port, token)
        ws.cmd("Page.navigate", {"url": url})
        time.sleep(2.5)
    # 第一步永远是教程：真点一遍（弹出→翻6屏→开始使用→记住），顺手把弹层关干净——
    # 不关的话它盖着整页，后面给报告用的截图就全是一张教程卡片
    tut_ok = False
    try:
        rt = ws.cmd("Runtime.evaluate", {"expression": TUT_JS, "awaitPromise": True, "returnByValue": True})
        vt = rt.get("result", {}).get("result", {}).get("value")
        if not vt:
            print("新手教程脚本异常:", json.dumps(rt.get("result", {}).get("exceptionDetails", rt), ensure_ascii=False)[:600])
        tut = json.loads(vt) if vt else {"fail": "脚本没返回"}
        print("--- 新手教程 ---")
        print(json.dumps(tut, ensure_ascii=False, indent=2))
        tut_ok = not tut.get("fail")
    except Exception as e:
        print("新手教程步骤异常:", e)

    # 再看目录栏：逐个栏目真点一遍（每次必须恰好一栏可见、高亮跟随；未解锁的栏目点了要有反应）
    nav_ok = False
    try:
        r1 = ws.cmd("Runtime.evaluate", {"expression": NAV_JS, "awaitPromise": True, "returnByValue": True})
        v1 = r1.get("result", {}).get("result", {}).get("value")
        if not v1:
            print("目录栏脚本异常:", json.dumps(r1.get("result", {}).get("exceptionDetails", r1), ensure_ascii=False)[:600])
        nav = json.loads(v1) if v1 else {"fail": "脚本没返回"}
        print("--- 目录栏 ---")
        print(json.dumps(nav, ensure_ascii=False, indent=2))
        nav_ok = not nav.get("fail")
    except Exception as e:
        print("目录栏步骤异常:", e)

    # 再真点一次界面上的扫描按钮（自定义 → 扫这个文件夹）——这条路径以前没人点过
    scan_ok = False
    try:
        r1b = ws.cmd("Runtime.evaluate", {"expression": SCAN_JS, "awaitPromise": True, "returnByValue": True})
        v1b = r1b.get("result", {}).get("result", {}).get("value")
        if not v1b:
            print("界面扫描脚本异常:", json.dumps(r1b.get("result", {}).get("exceptionDetails", r1b), ensure_ascii=False)[:600])
        sc = json.loads(v1b) if v1b else {"fail": "脚本没返回"}
        print("--- 界面扫描 ---")
        print(json.dumps(sc, ensure_ascii=False, indent=2))
        scan_ok = not sc.get("fail")
    except Exception as e:
        print("界面扫描步骤异常:", e)

    # 然后看空间地图：真点文件夹方块 → 必须钻进去（面包屑跟着动）；顺手抓一张图给报告用
    tm_ok = False
    try:
        r2 = ws.cmd("Runtime.evaluate", {"expression": TM_JS, "awaitPromise": True, "returnByValue": True})
        v2 = r2.get("result", {}).get("result", {}).get("value")
        if not v2:
            # 脚本抛异常时 CDP 不给 value，只给 exceptionDetails——不打出来就只能看到"没返回"
            print("空间地图脚本异常:", json.dumps(r2.get("result", {}).get("exceptionDetails", r2), ensure_ascii=False)[:600])
        tm = json.loads(v2) if v2 else {"fail": "脚本没返回"}
        print("--- 空间地图 ---")
        print(json.dumps(tm, ensure_ascii=False, indent=2))
        tm_ok = (not tm.get("fail")) and tm.get("cells0", 0) >= 1 and tm.get("drilled", 0) >= 1
        shot = ws.cmd("Page.captureScreenshot", {"format": "png", "captureBeyondViewport": False})
        b64 = shot.get("result", {}).get("data")
        if b64:
            with open("build/uitest_treemap.png", "wb") as f:
                f.write(base64.b64decode(b64))
            print("空间地图截图: build/uitest_treemap.png")
    except Exception as e:
        print("空间地图步骤异常:", e)

    # 算法演示：按上面 ARCH_JS 的覆盖清单真点一遍（2026-10-05 与系统架构合并后的新功能）
    arch_ok = False
    try:
        r3 = ws.cmd("Runtime.evaluate", {"expression": ARCH_JS, "awaitPromise": True, "returnByValue": True})
        v3 = r3.get("result", {}).get("result", {}).get("value")
        if not v3:
            print("算法演示脚本异常:", json.dumps(r3.get("result", {}).get("exceptionDetails", r3), ensure_ascii=False)[:600])
        ad = json.loads(v3) if v3 else {"fail": "脚本没返回"}
        print("--- 算法演示 ---")
        print(json.dumps(ad, ensure_ascii=False, indent=2))
        arch_ok = not ad.get("fail")
    except Exception as e:
        print("算法演示步骤异常:", e)

    res = ws.cmd("Runtime.evaluate", {"expression": DRIVE_JS, "awaitPromise": True, "returnByValue": True})
    val = res.get("result", {}).get("result", {}).get("value")
    if not val:
        print("UITEST_FAIL 脚本没返回:", json.dumps(res)[:400])
        return 1
    data = json.loads(val)
    print(json.dumps(data, ensure_ascii=False, indent=2))
    # 叶子判据逐条列出来，条数跟着列表走（上层脚本按这个数如实记账，不再拍脑袋写死）
    conds = [
        data.get("armedLabel") == "再点一次确认",
        data.get("armedClass") is True,
        data.get("rowDone") is True,
        bool(data.get("chip")),
        any(t.startswith("ok") for t in data.get("toasts", [])),
        bool(data.get("swept")),
        not str(data.get("title", "")).startswith("ERR:"),
        tm_ok, nav_ok, scan_ok, tut_ok, arch_ok,
    ]
    ok = all(conds)
    print("UITEST_ASSERTIONS=%d" % len(conds))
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
        ver = json.load(urllib.request.urlopen("http://localhost:%s/json/version" % cdp_port, timeout=3))
        bws = WS(ver["webSocketDebuggerUrl"])
        bws.cmd("Browser.close")
    except Exception:
        pass
    print("UITEST_PASS" if ok else "UITEST_FAIL")
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
