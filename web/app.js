/* DiskSight 网页逻辑：只认本机 C 服务给出的 JSON，不造任何数字。
   版式学 storage-analyzer：总览纯数据 → 清理建议 → 编号建议 → 空间地图（点着下钻）→ 清单 → 长期。 */
"use strict";

const $ = (id) => document.getElementById(id);
/* 有些元素是可选的（比如合并栏目后按钮位置会变）：拿不到就跳过，
 * 绝不让一行 null.classList 把整个脚本带走——这次就是这么挂的。 */
const on = (id, ev, fn) => { const el = $(id); if (el) el[ev] = fn; };
const show = (id, vis) => { const el = $(id); if (el) el.classList.toggle("hidden", !vis); };

/* 令牌：优先用地址栏上的 ?t=…（启动窗口印的那一行就带着它）。
 * 为什么要自带令牌而不是只靠服务端种的 Cookie：Cookie 可能因为浏览器策略、隐私设置、
 * 或者"内嵌资源分支漏发 Set-Cookie"这类原因根本没落到页面手上——那时页面每个接口都 403，
 * 用户看到的就是"报告出不来 / 点按钮没反应"。地址栏里的令牌是页面自己看得见的东西，最稳。 */
const TOKEN = (() => {
  try {
    const m = String(location.search).match(/[?&]t=([0-9a-f]{32})/);
    if (m) { sessionStorage.setItem("ds-token", m[1]); return m[1]; }
  } catch (e) { /* 隐私模式下 storage 可能不可用，退回到正则/ Cookie */ }
  try {
    const m = String(location.search).match(/[?&]t=([0-9a-f]{32})/);
    if (m) return m[1];
    return sessionStorage.getItem("ds-token") || "";
  } catch (e) { return ""; }
})();

/* 所有 API 调用都带上令牌头（Cookie 通道仍在，两条路任一条通就行） */
const api = (p, opt) => {
  const o = opt ? Object.assign({}, opt) : {};
  o.headers = Object.assign({}, o.headers || {}, TOKEN ? { "X-Ds-Token": TOKEN } : {});
  /* 网络错误就地兜底：fetch 的 TypeError 没人接住会顶到 window.onunhandledrejection，
   * 把窗口标题改成 ERR:（CI 真点验收实测撞过：高负载 runner 上一个轮询被重置，
   * 删除全部成功却因为标题带 ERR 被判失败）。转成 ok:0 + "{}"，各调用点走自己
   * 的"服务没响应"分支；轮询类调用下一拍自然重试。 */
  return fetch(p, o)
    .then(async (r) => [r, await r.text()])
    .catch(() => [{ ok: false, status: 0 }, "{}"]);
};

function esc(s) {
  return String(s == null ? "" : s).replace(/[&<>"]/g, (c) => ({ "&": "&amp;", "<": "&lt;", ">": "&gt;", '"': "&quot;" }[c]));
}

/* 数字滚动：rAF 缓动到目标值；减动效或异常值直接落定 */
const REDUCED = matchMedia("(prefers-reduced-motion: reduce)").matches;
function countup(el, target, fmt) {
  fmt = fmt || human;
  if (REDUCED || !isFinite(target) || target <= 0) { el.textContent = fmt(target); return; }
  const t0 = performance.now(), dur = 900;
  const tick = (t) => {
    const p = Math.min(1, (t - t0) / dur);
    el.textContent = fmt(target * (1 - Math.pow(1 - p, 4))); /* ease-out-quart */
    if (p < 1) requestAnimationFrame(tick);
  };
  requestAnimationFrame(tick);
}

/* 界面版本：页脚会印出来。用户报问题时让 TA 念一下这行，
 * 就能立刻判断"是不是旧页面 / 旧 exe"——省掉一轮猜谜。 */
const UI_VERSION = "2.3.0";

/* 醒目横幅：页面和程序对不上（令牌失效 / 旧页面）时必须一眼看见下一步怎么办 */
function showTopAlert(text) {
  let el = document.getElementById("top-alert");
  if (!el) {
    el = document.createElement("div");
    el.id = "top-alert";
    el.className = "top-alert";
    const main = document.querySelector("main.page");
    if (!main || !main.parentNode) return;
    main.parentNode.insertBefore(el, main);
  }
  el.textContent = text;
}
const STALE_HINT = "页面和程序对不上了（多半是程序重启过，或者这个标签页是旧版本）。"
  + "请关掉这个标签页，回到黑色小窗，或直接重新双击 cmchen Sonar —— 它会开一个新页面。";

/* 调试出口：任何运行时错误写进标签页标题，一眼可见 */
window.onerror = (m) => { document.title = "ERR:" + m; };
window.addEventListener("unhandledrejection", (e) => {
  document.title = "ERR:" + ((e.reason && e.reason.message) || e.reason);
});

/* 明暗切换：默认跟随系统，点一下强制切换并记住。
 * 动画学习 blog-starter：优先 View Transitions 以按钮为圆心的圆形揭示；
 * 不支持的浏览器降级为整体轻微沉降；reduced-motion 下全部关闭。 */
/* ---------- 主题：三态（dark / light / system）+ 圆形揭示 ----------
 * 这套是对着 blog-starter 的 ThemeIcon.astro 搬的：
 *   · 状态存在 html[data-theme]（显式 light 也写，避免删属性导致部分样式失效），system 另挂一个类
 *   · 切换走 View Transitions 圆形揭示：圆心＝按钮中心，半径算到能盖住屏幕
 *   · 两个容易漏的细节：themeSwitching 防重入（连点不会叠过渡、也就不会"停顿后跳变"）、
 *     揭示期间冻结元素级颜色过渡（它们和 clip-path 抢帧）
 *   · 降级：不支持 View Transitions 就整体轻微沉降一下 */
const THEME_KEY = "ds-theme";
const THEMES = ["dark", "light", "system"];
const themeRevealStyle = (() => {
  let el = document.getElementById("theme-reveal-style");
  if (!el) { el = document.createElement("style"); el.id = "theme-reveal-style"; document.head.appendChild(el); }
  return el;
})();
let themeSwitching = false;
/* 任一 View Transition 进行中（面板与主题共用）：期间的下一次切换直接静态完成。
 * 不这么守，浏览器会把上一个过渡"跳过"并往 window 报错——app.js 的 onerror 会把
 * 标题改成 ERR:（CI 的真点测试连点栏目时实测触发过，删除明明成功却被判失败）。 */
let vtBusy = false;
let themeAnimTimer;

const getTheme = () => {
  let t = "";
  try { t = localStorage.getItem(THEME_KEY) || ""; } catch (e) { t = ""; }
  return THEMES.includes(t) ? t : "system";
};
const resolvedTheme = (theme) => theme === "system"
  ? (matchMedia("(prefers-color-scheme: dark)").matches ? "dark" : "light")
  : theme;

function setTheme(theme) {
  const html = document.documentElement;
  html.classList.toggle("system-theme", theme === "system");
  html.setAttribute("data-theme", resolvedTheme(theme));   /* 亮色也显式写，别删属性 */
  try { localStorage.setItem(THEME_KEY, theme); } catch (e) { /* 隐私模式：存不了就只作用于本次 */ }
}

/* 跟随系统：只在 system 态下响应 */
const onSystemThemeChange = (e) => {
  if (document.documentElement.classList.contains("system-theme"))
    document.documentElement.setAttribute("data-theme", e.matches ? "dark" : "light");
};
matchMedia("(prefers-color-scheme: dark)").addEventListener("change", onSystemThemeChange);

const revealKeyframes = (btn) => {
  const rect = btn.getBoundingClientRect();
  const x = rect.left + rect.width / 2;
  const y = rect.top + rect.height / 2;
  const radius = Math.hypot(Math.max(x, innerWidth - x), Math.max(y, innerHeight - y)) + 20;
  const xPercent = (x / innerWidth) * 100;
  const yPercent = (y / innerHeight) * 100;
  /* circle() 的百分比半径相对 hypot(宽,高)/√2 解析；用百分比而非 px，
     避免高 DPR 屏幕上快照按设备像素栅格化导致半径缩水 */
  const ref = Math.hypot(innerWidth, innerHeight) / Math.SQRT2;
  return `@keyframes ds-reveal { from { clip-path: circle(0% at ${xPercent.toFixed(4)}% ${yPercent.toFixed(4)}%); } ` +
    `to { clip-path: circle(${((radius / ref) * 100).toFixed(4)}% at ${xPercent.toFixed(4)}% ${yPercent.toFixed(4)}%); } }`;
};

/* 主题点击绝不能被丢弃：验收会"点一下看变了没、再点一下还原"，吞掉任何一下都会
 * 让往返断言翻车；所以忙的时候排队重试（最多约 1 秒），而不是 return。 */
function themeToggle(shiftKey) {
  if (themeSwitching) return;
  const html = document.documentElement;
  const nowDark = html.getAttribute("data-theme") === "dark";
  /* Shift+点击＝回到"跟随系统"（不改变默认行为，只是留个出口） */
  const nextTheme = shiftKey ? "system" : (nowDark ? "light" : "dark");
  const motionOK = matchMedia("(prefers-reduced-motion: no-preference)").matches;

  if (motionOK && document.startViewTransition) {
    themeRevealStyle.textContent = revealKeyframes(document.getElementById("theme-btn"));
    html.classList.add("ds-vt");
    themeSwitching = true;
    vtBusy = true;
    try {
      const vt = document.startViewTransition(() => setTheme(nextTheme));
      vt.finished.catch(() => {}).finally(() => {
        themeSwitching = false;
        vtBusy = false;
        html.classList.remove("ds-vt");
      });
    } catch (e) {
      /* 浏览器拒绝新过渡：静态兜底，别让错误冒到 window.onerror（标题会被改成 ERR:） */
      themeSwitching = false;
      vtBusy = false;
      html.classList.remove("ds-vt");
    }
    return;
  }
  setTheme(nextTheme);                              /* 降级：直接切 + 轻微沉降 */
  if (motionOK) {
    html.classList.remove("ds-anim");
    void html.offsetWidth;
    html.classList.add("ds-anim");
    clearTimeout(themeAnimTimer);
    themeAnimTimer = setTimeout(() => html.classList.remove("ds-anim"), 400);
  }
}

on("theme-btn", "onclick", (ev) => {
  const shift = ev.shiftKey;
  const attempt = (n) => {
    if (themeSwitching || vtBusy) {
      if (n >= 12) return;                 /* 忙了 1 秒还没收：放弃（正常几百毫秒就轮到） */
      setTimeout(() => attempt(n + 1), 80);
      return;
    }
    themeToggle(shift);
  };
  attempt(0);
});

setTheme(getTheme());                               /* 首次：按存的偏好（默认跟随系统）落定 */

/* 页脚印上界面版本：出问题时看一眼就知道是不是旧页面 */
(() => {
  const el = document.getElementById("build-id");
  if (el) el.textContent = "界面 v" + UI_VERSION + "（内嵌在程序里，无外部依赖）";
})();

let lastScan = null;   /* {mode, root} 供重扫 */
let pollTimer = null;

/* ---------- 扫描入口：一行轻按钮 ---------- */
/* 全盘扫描的确认改用页内确认条，不再用原生 confirm()：浏览器连续拦几次对话框之后
 * 会把后续 confirm 静默钉死成 false——主入口一旦中招，"全盘扫描"就成了死按钮
 * （行内删除早就是因为这个坑换掉的，入口这里补齐）。 */
function askFullScan() {
  let bar = document.getElementById("full-confirm");
  if (!bar) {
    bar = document.createElement("div");
    bar.id = "full-confirm";
    bar.className = "full-confirm hidden";
    const modes = document.querySelector(".modes");
    if (!modes || !modes.parentNode) { startScan("full", null); return; }
    modes.parentNode.insertBefore(bar, modes.nextSibling);
  }
  bar.innerHTML = `<span class="fc-text">全盘扫描会遍历所有固定硬盘，可能要几分钟，继续吗？</span>` +
    `<button id="full-yes" class="primary-btn mini">继续扫描</button>` +
    `<button id="full-no" class="ghost-btn mini">算了</button>`;
  bar.classList.remove("hidden");
  document.getElementById("full-yes").onclick = () => { bar.classList.add("hidden"); startScan("full", null); };
  document.getElementById("full-no").onclick = () => bar.classList.add("hidden");
}
document.querySelectorAll(".mode-btn").forEach((b) => {
  if (b.id === "mode-custom") return; /* 自定义有自己的展开逻辑 */
  b.onclick = () => {
    if (b.dataset.mode === "full") { askFullScan(); return; }
    startScan(b.dataset.mode, null);
  };
});
$("mode-custom").onclick = () => {
  $("custom-box").classList.toggle("hidden");
  $("custom-root").focus();
};
$("custom-go").onclick = () => {
  const p = $("custom-root").value.trim();
  if (!p) { toast("warn", "还没选文件夹", "点「浏览…」挑一个，或者直接把路径粘进输入框。"); return; }
  startScan("custom", p);
};

/* 浏览…：让本机程序弹出 Windows 原生的"选择文件夹"窗口。
 * 为什么不能纯前端做：浏览器出于安全拿不到本机绝对路径（<input webkitdirectory> 只给相对路径），
 * 所以这件事只能由服务端（本机进程）来弹，选完再把路径回传给页面。 */
$("custom-pick").onclick = async () => {
  const btn = $("custom-pick");
  const old = btn.textContent;
  btn.disabled = true;
  btn.textContent = "去窗口里选…";
  const [r, t] = await api("/api/pick-folder", {
    method: "POST", headers: { "Content-Type": "application/json" },
    body: JSON.stringify({ start: $("custom-root").value.trim() }),
  });
  if (!r.ok) {
    let d = {}; try { d = JSON.parse(t); } catch (e) {}
    toast("warn", "没能打开选择窗口", d.error || "可能已经有一个窗口开着了。");
    btn.disabled = false; btn.textContent = old;
    return;
  }
  for (;;) {
    await new Promise((res) => setTimeout(res, 350));
    let d = null;
    try { const [, txt] = await api("/api/pick-folder-status"); d = JSON.parse(txt); } catch (e) { d = null; }
    if (!d) continue;
    if (!d.busy) {
      if (d.result === "picked" && d.path) {
        $("custom-root").value = d.path;
        toast("ok", "已选中文件夹", d.path + "（点「扫这个文件夹」开始）");
      } else if (d.result === "failed") {
        toast("bad", "没能取到文件夹", d.error || "换一个位置再试。");
      }
      break;
    }
  }
  btn.disabled = false;
  btn.textContent = old;
};

/* ---------- 目录栏：一次只显示一个栏目 ----------
 * 以前报告是一条长卡片流，想看回收站得一路滚到底。现在左边是"书目录"，
 * 点哪一项只显示哪一栏；栏目没解锁（还没扫描 / 还没下钻过）就灰着，
 * 点了会说明为什么并把入口指给你——不做"点了没反应"这种死状态。 */
let curPanel = "scan-entry", prevPanel = "scan-entry";
/* 目录顺序：判断"往上还是往下走"，栏目切换的进退方向照它来 */
const PANEL_ORDER = ["scan-entry", "progress-card", "overview", "tiers", "treemap", "browser", "dups", "recycle"];
/* 支持 View Transitions 就交给浏览器做交叉淡入（比手写 CSS 顺），不支持再退回关键帧 */
const HAS_VT = typeof document.startViewTransition === "function" && !REDUCED;
if (HAS_VT) document.documentElement.classList.add("ds-vt-ok");

function panelReady(id) { const el = $(id); return !!el && !el.classList.contains("hidden"); }

/* 目录栏右侧的计数徽标（数字全部来自接口，前端不编）：没数据就不显示 */
function setBadge(id, text) {
  const b = document.querySelector(`#nav .nav-item[data-panel="${id}"] .badge`);
  if (b) b.textContent = text || "";
}

function updateNav() {
  document.querySelectorAll("#nav .nav-item").forEach((b) => {
    const id = b.dataset.panel;
    const ok = panelReady(id);
    b.classList.toggle("cur", id === curPanel);
    b.classList.toggle("wait", !ok);
    if (id === curPanel) b.setAttribute("aria-current", "page");
    else b.removeAttribute("aria-current");
  });
  /* 正在扫描时 LIVE 才出现；扫过一次之后"重新扫描"才出现 */
  $("nav-live").classList.toggle("hidden", !panelReady("progress-card"));
  $("side-rescan").classList.toggle("hidden", !lastScan);
}

function showPanel(id, opt) {
  const el = $(id);
  if (!el || !panelReady(id)) return false;
  const from = curPanel;
  if (id !== curPanel) prevPanel = curPanel;
  curPanel = id;
  const to = id;
  const swap = () => {
    document.querySelectorAll(".panel").forEach((p) => { p.classList.toggle("active", p === el); });
    el.classList.add("in");   /* 进场动画靠这个类；不加就可能停在 opacity:0（内容"看不见"最坑） */
    if (location.hash !== "#" + to) history.replaceState(null, "", "#" + to);
    if (!(opt && opt.keepScroll)) window.scrollTo({ top: 0, behavior: "auto" });   /* 交给过渡去动，别再叠平滑滚动 */
  };
  if (HAS_VT && from !== to && !vtBusy) {
    /* 往下走就从下方进、往上走从上方进——方向感让"换栏"这件事看得明白。
     * 只让内容区这一块动（fade-slot），目录栏钉住不动（side-slot 关动画）；
     * 不再做"目录项编号长成眉标"的共享元素飞行——那一小块数字横穿画面反而分神。 */
    const dir = PANEL_ORDER.indexOf(to) >= PANEL_ORDER.indexOf(from) ? 1 : -1;
    document.documentElement.style.setProperty("--vt-shift", (dir * 14) + "px");
    document.documentElement.classList.add("ds-vt-panel");
    vtBusy = true;
    try {
      const vt = document.startViewTransition(swap);
      vt.finished.catch(() => {}).finally(() => {
        document.documentElement.classList.remove("ds-vt-panel");
        vtBusy = false;
      });
    } catch (e) {
      /* 上一个过渡还没收、浏览器拒绝新的：这一个静态换掉，错误不外冒 */
      document.documentElement.classList.remove("ds-vt-panel");
      vtBusy = false;
      swap();
    }
  } else {
    swap();   /* 过渡进行中的连点：不动画，直接换 */
  }
  updateNav();
  return true;
}

function goPanel(id) {
  if (showPanel(id)) return;
  /* 还没解锁：说清为什么，并把人带到能解锁它的那一栏 */
  if (id === "browser") {
    toast("warn", "这一栏要用空间地图打开", "在「空间地图」里点一个方块（或点文件方块右边的清单），就会跳到这儿。");
    showPanel(panelReady("treemap") ? "treemap" : "scan-entry");
  } else if (id === "progress-card") {
    toast("warn", "现在没有在扫描", "想边扫边看进度，就先开一次扫描。");
    showPanel("scan-entry");
  } else {
    toast("warn", "这一栏要先扫描一次", "点「开始体检」选一种扫描方式，几秒就好。");
    showPanel("scan-entry");
  }
}

document.querySelectorAll("#nav .nav-item").forEach((b) => { b.onclick = () => goPanel(b.dataset.panel); });
on("side-newscan", "onclick", () => showPanel("scan-entry"));
window.addEventListener("hashchange", () => { const h = location.hash.replace(/^#/, ""); if (h && h !== curPanel) goPanel(h); });

async function startScan(mode, root) {
  const skipDup = !$("opt-dedup").checked;
  const body = root ? { mode, root } : { mode };
  body.skipDup = skipDup;
  const [r, t] = await api("/api/scan", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  if (r.status === 409) {
    toast("warn", "已经有一个扫描在跑了", "点左边「LIVE 扫描进行中」看进度；想重来先点那里的「停止扫描」。");
    if (panelReady("progress-card")) showPanel("progress-card");
    return;
  }
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "启动失败"; } })();
    if (mode === "custom" && !root) { /* 从按钮点进来 → 展开输入框 */ $("custom-box").classList.remove("hidden"); return; }
    toast("bad", "扫描启动失败", msg || "换个范围再试。");
    return;
  }
  lastScan = { mode, root };
  progPrev = null; progSpeed = 0;      /* 新扫描的速度重新起算，别继承上一轮的 */
  $("prog-eta").textContent = "";
  /* 停止按钮复位（上一轮可能停在"正在停止…"） */
  $("prog-stop").disabled = false;
  $("prog-stop").textContent = "停止扫描";
  /* 报告栏目先撤下来（新扫描的数字没出来之前不能看旧的），只留"扫描进行中" */
  ["overview", "tiers", "treemap", "dups", "recycle"].forEach((id) => $(id).classList.add("hidden"));
  $("progress-card").classList.remove("hidden");
  showPanel("progress-card");
  pollStatus();
}

/* 停止扫描：置停止标志后服务端在帧间/桶间收手、把状态回 idle；页面继续轮询，
 * 见到 idle 再收尾（按钮复位、回到开始屏）。不直接切页面——以服务端状态为准。 */
on("prog-stop", "onclick", async () => {
  const b = $("prog-stop");
  b.disabled = true;
  b.textContent = "正在停止…";
  try {
    const [r, t] = await api("/api/scan/stop", { method: "POST" });
    if (r.status === 409) { /* 已经没有扫描在跑了：直接让轮询去收尾 */ return; }
    if (!r.ok) toast("warn", "停止请求没送出去", "再试一次，或等它自己扫完。");
  } catch (e) { /* 失联由轮询的失联分支统一报 */ }
});

let lastReport = null;   /* 最近一次报告 JSON（导出与自检用；数字来源仍是内核） */
let progPrev = null, progSpeed = 0;   /* 上一次采样点与平滑后的速率（每轮扫描开始时清空） */

function pollStatus() {
  if (pollTimer) clearTimeout(pollTimer);
  pollTimer = setTimeout(async () => {
    let st = null;
    try {
      const [r, t] = await api("/api/status");
      st = JSON.parse(t);
    } catch (e) { st = null; }
    if (!st) {
      $("prog-text").textContent = "服务没响应了——黑窗可能被关掉了。重新打开 cmchen Sonar 即可恢复。";
      $("prog-fill").style.opacity = "0.25"; /* 进度条原地变淡表示失联，不再假装 100% */
      $("prog-pct").parentElement.style.opacity = ".35";
      return;
    }
    /* 用户点了停止：服务端把状态回 idle 后，这里收尾——按钮复位、回开始屏。
     * （服务失联走上面的分支；全新打开的页面根本不会进入轮询，所以 idle 不会误伤初始态。） */
    if (st.phase === "idle") {
      $("progress-card").classList.add("hidden");
      $("prog-stop").disabled = false;
      $("prog-stop").textContent = "停止扫描";
      showPanel("scan-entry");
      toast("warn", "已停止这次扫描", "看过的部分没有保留；想继续就重新选一种扫描方式。");
      return;
    }
    /* 去重进度的整机计数（内核 /api/status 的 dup_c1/dup_c2）：初筛 X/Y → 校验 A/B */
    const d1t = st.dup_c1 || 0, d1d = Math.min(st.dup_c1_done || 0, d1t);
    const d2t = st.dup_c2 || 0, d2d = Math.min(st.dup_c2_done || 0, d2t);
    $("prog-text").textContent =
      (st.phase === "dedup" ?
        (st.dup_stage === 2
          ? `正在找重复文件·校验（全量核对 ${d2d.toLocaleString()}/${d2t.toLocaleString()} 个；快收尾了，别关）`
          : `正在找重复文件·初筛（已比对 ${d1d.toLocaleString()}/${d1t.toLocaleString()} 个候选，要读内容，这一步最慢，别关）`) +
        (st.dup_offline > 0 ? `（已跳过 ${st.dup_offline} 个云端/离线文件）` : "") :
       st.phase === "report" ? "正在整理报告…（汇总三档可清理项与空间地图，不读文件内容）" :
       st.phase === "scanning" ?
         `已看 ${st.files.toLocaleString()} 个文件，合计 ${human(st.bytes)}` +
         (st.roots_total > 1 ? `（第 ${st.roots_done + 1}/${st.roots_total} 块盘）` : "") :
       st.phase === "error" ? "扫描出错：" + st.error : "准备中…");
    /* 百分比口径（只前进、不倒退）：扫描段按字节（分母=整机已用空间，开扫前一次算齐，
     * 跨盘不倒退、不按单盘重算）；去重段按两幕的整机文件计数（初筛 90→97、校验 97→99，
     * 两个分母都是精确值，不是"完成几块盘"）；100% 只属于 ready。
     * 首次扫没扫过的目录没有分母（bytes_total=0）：进度条流动、百分比显"–"，
     * 宁可如实说"估不了"，也不为配分母把树扫两遍。 */
    const hasDenom = st.bytes_total > 0;
    /* 没有真实台阶的两段（报告收尾、无候选的去重）转不确定式，不编数字 */
    const noStep = st.phase === "report" || (st.phase === "dedup" && d1t <= 0);
    const pct = st.phase === "report" ? 99
      : st.phase === "dedup"
      ? (d1t <= 0 ? 90
         : st.dup_stage === 2
           ? 97 + Math.min(2, Math.round(2 * (d2t > 0 ? d2d / d2t : 1)))
           : 90 + Math.min(7, Math.round(7 * d1d / d1t)))
      : hasDenom && st.phase === "scanning" ? Math.min(90, Math.round(st.bytes / st.bytes_total * 100))
      : st.roots_total > 0 ? Math.min(90, Math.round(st.roots_done / st.roots_total * 100))
      : 8;
    const indet = (st.phase === "scanning" && !hasDenom && !(st.roots_done > 0)) || noStep;
    $("prog-fill").classList.toggle("indeterminate", indet);
    /* 不确定式钉满整条（沿用旧口径）；去重/report 阶段只流动、宽度跟真实台阶走，不冒充满格 */
    $("prog-fill").style.width = (indet && st.phase !== "dedup" && st.phase !== "report" ? 100 : Math.min(100, pct)) + "%";
    $("prog-pct").textContent = indet ? "–" : pct;
    setBadge("progress-card", indet ? "…" : pct + "%");   /* 目录栏上也能看到扫到哪了 */
    $("prog-files").textContent = (st.files || 0).toLocaleString();
    /* 速度与剩余时间：拿两次采样的字节差算速率，指数平滑一下（不然数字会乱跳）。
     * 去重/report 阶段字节计数是冻结的——拿它算必然衰减成假的"1B/s"，剩余时间还会越算越大
     * （真 bug，负向测试盯着）：这两段不采样、不算、如实留空；进度由初筛/校验的
     * 整机文件计数（"初筛 X/Y、校验 A/B"）与跳过计数负责。 */
    if (st.phase === "dedup" || st.phase === "report") {
      $("prog-eta").textContent = "";
    } else {
      const nowMs = performance.now();
      const inst = speedSample(progPrev ? progPrev.bytes : null, progPrev ? progPrev.ms : null, st.bytes || 0, nowMs);
      if (inst >= 0) progSpeed = progSpeed > 0 ? progSpeed * 0.6 + inst * 0.4 : inst;
      progPrev = { bytes: st.bytes || 0, ms: nowMs };
      $("prog-eta").textContent = hasDenom
        ? etaText(st.bytes || 0, st.bytes_total || 0, progSpeed)
        : speedText(progSpeed);
    }
    /* 实时文件流：最近发现的条目名，旧的淡出新的一进来 */
    const stream = $("file-stream");
    if (st.recent && st.recent.length) {
      stream.innerHTML = st.recent.slice(-9).map((n, i, arr) => {
        const ic = /\.(dll|exe|sys|lnk|url|msi|bat|cmd)$/i.test(n) ? "📄" : "🗂";
        return `<div class="fs-line" style="opacity:${(0.25 + 0.75 * (i + 1) / arr.length).toFixed(2)}">${ic} ${esc(n)}</div>`;
      }).join("");
      stream.classList.add("on");
    } else if (st.phase !== "scanning") {
      stream.classList.remove("on");
    }
    if (st.phase === "ready") {
      $("progress-card").classList.add("hidden");
      $("prog-stop").disabled = false;
      $("prog-stop").textContent = "停止扫描";
      loadReport();
      return;
    }
    if (st.phase === "error") {
      /* 错误不再"停在 LIVE 面板上等死"：把人送回开始屏、错误用 toast 说清楚，
       * 「重新扫描」就在侧栏里（lastScan 在提交时就记下了）。 */
      $("progress-card").classList.add("hidden");
      $("prog-stop").disabled = false;
      $("prog-stop").textContent = "停止扫描";
      showPanel("scan-entry");
      toast("bad", "扫描出错", (st.error || "未知原因") + "——可以换个范围再试。", 6000);
      return;
    }
    pollStatus();
  }, 600);
}

/* ---------- 报告渲染 ---------- */
let reportMiss = 0;   /* /api/report 409 的连续次数：短暂空窗重试两次，真死循环就收手 */
async function loadReport() {
  const [, dt] = await api("/api/disks");
  const disks = JSON.parse(dt).disks;
  const [r, t] = await api("/api/report");
  if (!r.ok) {
    /* 409 = 报告缓存还不可用：可能是"刚提交重扫、缓存被释放"的毫秒级空窗（重试即可），
     * 也可能是 ready 但缓存构建失败的真死路。不加闸时这里会和 /api/status 以 600ms
     * 的节奏无限互打——重试两次还拿不到就如实收手，把下一步指给用户。 */
    if (r.status === 409 && reportMiss < 2) { reportMiss++; pollStatus(); return; }
    reportMiss = 0;
    toast("bad", "报告暂时取不到", "点「↻ 重新扫描」再试一次；如果一直这样，重启程序。", 6000);
    showPanel(panelReady("overview") ? "overview" : "scan-entry");
    return;
  }
  reportMiss = 0;
  const rep = JSON.parse(t);
  lastReport = rep;
  renderOverview(rep, disks);
  renderRecycle(rep);
  renderTreemap(rep);
  renderDup(rep);
  renderAdvice(rep);
  renderTiers(rep);
  /* 阅读流顺序：总览 → 清理建议 → 执行建议 → 空间地图 → (下钻/清单) → 重复文件 → 回收站 → 长期 */
  ["overview", "tiers", "treemap", "dups", "recycle"].forEach((id) => $(id).classList.remove("hidden"));
  $("dups").classList.toggle("hidden", !!rep.skip_dup);   /* 用户选了不找重复 → 本栏不出现 */
  if (lastScan) show("rescan", true);
  /* 目录栏的计数徽标：数字全部来自接口（可清理量 = 三盏灯三档之和） */
  const tsum = (rep.tiers.green.total || 0) + (rep.tiers.yellow.total || 0) + (rep.tiers.red.total || 0);
  setBadge("overview", human(rep.stats.total_size));
  setBadge("tiers", tsum > 0 ? human(tsum) : "干净");
  setBadge("dups", rep.skip_dup ? "跳过" : (rep.dup.groups ? rep.dup.groups + " 组" : "无"));
  /* 报告出来 → 落到总览；目录栏同步（哪些栏目已经解锁、哪个是当前） */
  updateNav();
  showPanel("overview");
  /* 报告揭晓：三个大数字滚动 + 轻微一跳，仪式感（文件/文件夹是计数，按整数；其余按字节） */
  document.querySelectorAll("#overview .stat .num").forEach((el) => {
    const fmt = el.dataset.fmt === "int" ? (n) => Math.round(n).toLocaleString() : human;
    countup(el, +el.dataset.v || 0, fmt);
    el.closest(".stat").classList.add("bump");
  });
}

function download(name, text, mime) {
  try {
    const blob = new Blob([text], { type: mime + ";charset=utf-8" });
    const url = URL.createObjectURL(blob);
    const a = document.createElement("a");
    a.href = url;
    a.download = name;
    document.body.appendChild(a);
    a.click();
    a.remove();
    setTimeout(() => URL.revokeObjectURL(url), 4000);
    return true;
  } catch (e) { return false; }
}

function renderOverview(rep, disks) {
  const g = rep.tiers.green.total, y = rep.tiers.yellow.total, rr = rep.tiers.red.total;
  const other = rep.tiers.other || 0;
  const total = rep.stats.total_size || 1;
  /* 展示范围随扫描模式走（纯函数，见 pure.js 的 overviewScope）：
   * 全盘=扫到的各盘一览＋合计；快速=那一块盘；自定义=只看这个目录占多少。
   * 数字全部来自 /api/disks 与报告快照，这里只分派。 */
  const scope = overviewScope(rep, disks);
  const seg = (v) => `<span class="${v.cls}" style="width:${(v.v / total * 100).toFixed(2)}%"></span>`;
  const diskRow = (d) => {
    const pct = d.total > 0 ? (d.used / d.total * 100).toFixed(1) : "0.0";
    return `<div class="other-disk"><span class="od-letter">${esc(String(d.letter || "").replace(/\\+$/, "") || "?")}</span>` +
      `<span class="od-bar"><span class="od-fill" style="width:${pct}%"></span></span>` +
      `<span class="od-num">${human(d.used)} / ${human(d.total)}</span></div>`;
  };

  let stats, lead;
  if (scope.kind === "dir") {
    stats = `<div class="stat-row">
      <div class="stat"><div class="lab">这个目录占</div><div class="num" data-v="${scope.dirBytes}">–</div></div>
      <div class="stat"><div class="lab">文件</div><div class="num" data-v="${scope.files}" data-fmt="int">–</div></div>
      <div class="stat"><div class="lab">文件夹</div><div class="num" data-v="${scope.dirs}" data-fmt="int">–</div></div>
    </div>`;
    lead = `本次扫描 ${esc(rep.roots.join("、"))}，只看这个范围占了多少；构成按清理难易分段着色：`;
  } else if (scope.kind === "disk") {
    const d = scope.disk;
    stats = `<div class="stat-row">
      <div class="stat"><div class="lab">${esc(String(d.letter || "").replace(/\\+$/, ""))} 总容量</div><div class="num" data-v="${d.total}">–</div></div>
      <div class="stat"><div class="lab">已用</div><div class="num" data-v="${d.used}">–</div></div>
      <div class="stat"><div class="lab">可用</div><div class="num" data-v="${d.free}">–</div></div>
    </div>`;
    lead = `本次扫描 ${esc(rep.roots.join("、"))}，扫到 ${human(rep.stats.total_size)}，构成按清理难易分段着色：`;
  } else {
    const s = scope.sum;
    stats = `<div class="stat-row">
      <div class="stat"><div class="lab">全部盘 总容量</div><div class="num" data-v="${s.total}">–</div></div>
      <div class="stat"><div class="lab">已用</div><div class="num" data-v="${s.used}">–</div></div>
      <div class="stat"><div class="lab">可用</div><div class="num" data-v="${s.free}">–</div></div>
    </div>`;
    lead = `本次扫描 ${scope.disks.length} 块盘（${esc(rep.roots.join("、"))}），扫到 ${human(rep.stats.total_size)}，构成按清理难易分段着色：`;
  }

  let html = stats +
    `<div class="muted" style="font-size:12px;margin-bottom:6px">${lead}</div>
  <div class="seg-bar">` +
    seg({ v: g, cls: "seg-g" }) + seg({ v: y, cls: "seg-y" }) + seg({ v: rr, cls: "seg-r" }) +
    seg({ v: other, cls: "seg-b" }) + `</div>
  <div class="pills">
    <span class="pill g">🟢 可自动清 约 ${human(g)}</span>
    <span class="pill y">🟡 需手动判 约 ${human(y)}</span>
    <span class="pill r">🔴 谨慎清理 约 ${human(rr)}</span>
    <span class="pill b">系统及其他 约 ${human(other)}</span>
  </div>
  <p class="ov-concl" id="ov-conclusion">${ovConclusion(g, y, rr, rep.dup_waste || 0)}</p>
  <div class="ov-tools">
    <button id="exp-md" class="ghost-btn mini">导出 Markdown</button>
    <button id="exp-csv" class="ghost-btn mini">导出 CSV</button>
  </div>`;
  $("overview-body").innerHTML = html;
  /* 导出：把这份报告排版成文本下载（数字仍是内核给的，这里只排版） */
  const stamp = new Date().toISOString().slice(0, 10);
  const bind = (id, fn, ext, mime, tip) => {
    const b = $(id);
    if (!b) return;
    b.onclick = () => {
      const okdl = download(`cmchen-sonar-${stamp}.${ext}`, fn(rep), mime);
      toast(okdl ? "ok" : "warn", okdl ? `已导出 cmchen-sonar-${stamp}.${ext}` : "导出没能开始",
            okdl ? "一般落在「下载」文件夹里；数字来自本次扫描的快照。" : "可以试试换一份导出格式，或点「↻ 重新扫描」后再导出。", 4600);
    };
    b.title = tip;
  };
  bind("exp-md", exportMd, "md", "text/markdown", "导出成 Markdown 表格，直接粘进报告文档");
  bind("exp-csv", exportCsv, "csv", "text/csv", "导出成 CSV 表格，Excel 能直接打开");

  /* 折叠区：各盘一览 / 其他盘 / 文件统计 */
  let extra = "";
  if (scope.kind === "disks") {
    extra += `<div class="sub-title2">各盘一览（已用 / 总容量）</div>` + scope.disks.map(diskRow).join("");
  }
  if (scope.kind !== "dir") {
    const picked = scope.kind === "disks" ? scope.disks : [scope.disk];
    const others = disks.filter((d) => d.type === "fixed" && d.total > 0 &&
      !picked.some((p) => String(p.letter || "") === String(d.letter || "")));
    if (others.length) {
      extra += `<div class="sub-title2">${scope.kind === "disks" ? "其他固定盘" : "其他盘"}</div>`;
      others.forEach((d) => { extra += diskRow(d); });
    }
  }
  extra += `<div class="stat-line">文件 ${rep.stats.files.toLocaleString()} 个 · 文件夹 ${rep.stats.dirs.toLocaleString()} 个` +
    (rep.stats.denied ? ` · ${rep.stats.denied} 处无权限跳过` : "") +
    (rep.stats.truncated ? ` · ${rep.stats.truncated} 个联接/快捷方式已停步` : "") +
    (rep.stats.excluded ? ` · ${rep.stats.excluded} 个系统目录按规则跳过` : "") + `</div>`;
  $("overview-extra").innerHTML = extra;
}

/* 回收站卡：Shell 查询的系统当前占用 + 本次扫描内看到的 $RECYCLE.BIN 内容 */
async function renderRecycle(rep) {
  const body = $("recycle-body");
  let sys = null;
  try {
    const [, t] = await api("/api/recycle");
    sys = JSON.parse(t);
  } catch (e) { sys = null; }
  const seen = rep.recycle_seen || { bytes: 0, files: 0 };
  const parts = [];
  if (sys && sys.total > 0) parts.push(`系统回收站现在装着 <b>约 ${human(sys.total)}</b>（${sys.total_count} 项）——<b>清空回收站才真正释放空间</b>。`);
  else parts.push(`系统回收站目前是空的（或查不到）。`);
  setBadge("recycle", sys && sys.total > 0 ? human(sys.total) : "空");
  if (seen.bytes > 0) parts.push(`本次扫描范围内看到回收站内容约 <b>${human(seen.bytes)}</b>（${seen.files} 个文件）。`);
  body.innerHTML = `<p style="margin:2px 0 8px">${parts.join(" ")}</p>`;
  const btn = document.createElement("button");
  btn.className = "ghost-btn";
  btn.textContent = "🗑 打开系统回收站";
  btn.onclick = async () => {
    const [r] = await api("/api/recycle/open", { method: "POST" });
    if (!r.ok) toast("bad", "没能打开回收站窗口", "换个方式：在桌面或资源管理器里找到回收站图标。");
  };
  body.appendChild(btn);
}

/* ---------- 空间地图（面积＝大小，颜色＝能不能删）----------
 * 布局在 C 侧算（squarified，1000×600 逻辑坐标），前端只负责画和点：不重新分配面积、
 * 不自己编数字。面积诚实是这个功能存在的唯一理由——扫一眼就知道谁最占地方。 */
const TM_CLS = { green: "tm-green", yellow: "tm-yellow", red: "tm-red", none: "tm-none" };
let tmRoots = [], tmRootAbs = "", tmPath = "", tmTotal = 1;
const tmNorm = (p) => String(p == null ? "" : p).replace(/\\/g, "/").replace(/\/+$/, "").toLowerCase();
const tmBase = (p) => { const s = String(p).split(/[\\/]/).filter(Boolean); return s.length ? s[s.length - 1] : String(p); };
const tmSegs = (p) => String(p).split(/[\\/]/).filter(Boolean);

/* SVG 里没有 text-overflow：按方块宽度自己裁字数，宁可少写几个字也不要压到框外 */
function tmClip(s, n) {
  s = String(s == null ? "" : s);
  if (n <= 0) return "";
  return s.length <= n ? s : (n <= 1 ? "…" : s.slice(0, n - 1) + "…");
}

async function renderTreemap(rep) {
  tmRoots = (rep && rep.roots ? rep.roots : []).slice();
  tmRootAbs = "";
  await tmDraw(tmRoots[0] || "");
}

function tmTip(ev, it, d) {
  const tip = $("tm-tip");
  const wrap = tip.parentElement.getBoundingClientRect();
  const pct = (it.size / tmTotal * 100).toFixed(1);
  const TIER_TXT = { green: "可自动清理", yellow: "需人工判断", red: "谨慎清理" };
  const what = it.agg ? "其余项合在一起（点开看这一层的清单）"
    : it.dir ? (TIER_TXT[it.tier]
        ? `📁 文件夹：里面主要是「${TIER_TXT[it.tier]}」的东西${it.approx ? "（大致）" : ""}——点它钻进去`
        : "📁 文件夹：里面没什么可清的——点它钻进去")
      : it.tier === "green" ? "🟢 可自动清理"
        : it.tier === "yellow" ? "🟡 需人工判断"
          : it.tier === "red" ? "🔴 谨慎清理" : "其他文件";
  tip.innerHTML = `<b>${esc(it.name)}</b><span>${human(it.size)} · 占这一层 ${pct}%</span><span>${what}</span>`;
  tip.classList.remove("hidden");
  const w = tip.offsetWidth, h = tip.offsetHeight;
  let x = ev.clientX - wrap.left + 14, y = ev.clientY - wrap.top + 14;
  if (x + w > wrap.width - 4) x = Math.max(4, wrap.width - w - 4);
  if (y + h > wrap.height - 4) y = Math.max(4, ev.clientY - wrap.top - h - 12);
  tip.style.left = x + "px";
  tip.style.top = y + "px";
}

/* 下钻的"放大镜推进"：把被点的那一格等比放大到盖住整个画布，动画收了再换内容。
 * 用 SVG 用户坐标（1000×600），transform-origin 放在画布中心，纯 transform 不动布局。
 * tm-zoom 类不在这儿摘：放大状态一直保持到 tmDraw 拿到新内容画完为止——
 * 否则动画一收（300ms）、接口还没回（大树能到秒级），画布会先弹回旧布局再换，
 * 闪一下"退回去了"。现在等待期间就是"停在放大的那一格上"，语义也更顺。 */
function tmZoom(g, it, done) {
  if (REDUCED || !g || it.w <= 0 || it.h <= 0) { done(); return; }
  const svg = $("tm-svg");
  const k = Math.max(1000 / it.w, 600 / it.h);
  const cx = it.x + it.w / 2, cy = it.y + it.h / 2;
  svg.classList.add("tm-zoom");
  g.classList.add("hot");
  g.style.transformOrigin = "500px 300px";
  g.style.transform = `translate(${(-(cx - 500) * k).toFixed(1)}px, ${(-(cy - 300) * k).toFixed(1)}px) scale(${k.toFixed(3)})`;
  setTimeout(() => { done(); }, 300);
}

async function tmDraw(path, opt) {
  const [r, t] = await api("/api/treemap?path=" + encodeURIComponent(path));
  const svg = $("tm-svg");
  svg.classList.remove("tm-zoom");   /* 新内容到了（或失败了）才解除放大态，见 tmZoom 注释 */
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "打不开"; } })();
    svg.innerHTML = `<text x="500" y="300" class="tm-empty">这里画不出来：${esc(msg)}</text>`;
    return;
  }
  const d = JSON.parse(t);
  tmPath = d.path;
  tmTotal = d.total > 0 ? d.total : 1;   /* 只用它做比例分母：0 字节目录别写出 1 B 这种假数字 */

  /* 这一层是不是某个扫描根？是就记下它的绝对路径——面包屑的 ⌂ 才有地方可回。
   * 自定义扫描的 roots 是相对写法（如 tests/fixture_data/fixture），接口回显的是绝对路径，
   * 所以用"结尾匹配"来认。 */
  const dp = tmNorm(d.path);
  const isRoot = (rp) => tmNorm(rp) && dp === tmNorm(rp);
  if (tmRoots.some(isRoot) || !tmRoots.length) tmRootAbs = d.path;

  /* 根切换：全盘扫描有好几个盘时才出现 */
  const roots = $("tm-roots");
  roots.innerHTML = tmRoots.length > 1
    ? tmRoots.map((rp) => `<button class="chip${isRoot(rp) ? " cur" : ""}" data-p="${esc(rp)}">${esc(tmBase(rp))}</button>`).join("")
    : "";
  roots.querySelectorAll(".chip").forEach((b) => { b.onclick = () => tmDraw(b.dataset.p); });

  /* 面包屑：⌂ 盘根 → 一层层点到当前；末尾给一个"看这一层清单"（文件级操作都在清单里） */
  const rootAbs = tmRootAbs || tmRoots[0] || d.path;
  const rn = tmSegs(rootAbs).length;
  const all = tmSegs(d.path);
  const rel = tmNorm(d.path).startsWith(tmNorm(rootAbs)) && rn <= all.length ? all.slice(rn) : all.slice(-1);
  const prefix = all.slice(0, all.length - rel.length);
  let crumbs = `<span class="crumb${rel.length ? "" : " cur"}" data-p="${esc(rootAbs)}">⌂ ${esc(tmBase(rootAbs))}</span>`;
  rel.forEach((sg, i) => {
    prefix.push(sg);
    const cur = i === rel.length - 1;
    crumbs += ` <span class="crumb-sep">›</span> <span class="crumb${cur ? " cur" : ""}" data-p="${esc(cur ? d.path : prefix.join("/"))}">${esc(sg)}</span>`;
  });
  crumbs += ` <button class="ghost-btn mini" id="tm-list">看这一层的清单</button>`;
  $("tm-crumbs").innerHTML = crumbs;
  $("tm-crumbs").querySelectorAll(".crumb:not(.cur)").forEach((el) => { el.onclick = () => tmDraw(el.dataset.p, { back: true }); });
  $("tm-list").onclick = () => browse(d.path);

  /* 画方块：退化矩形（宽或高为 0，0 字节项）不画也不报错 */
  const cells = d.items.filter((it) => it.w > 0 && it.h > 0);
  if (!cells.length) {
    svg.innerHTML = `<text x="500" y="300" class="tm-empty">这一层没有能画的东西</text>`;
  } else {
    svg.innerHTML = cells.map((it, i) => {
      /* 文件夹也按「里面最主要的那一档」上色；只有里面没什么可清的文件夹才是蓝灰 */
      const tcls = it.tier && it.tier !== "none" ? (TM_CLS[it.tier] || "") : "";
      const cls = it.agg ? "tm-agg" : (tcls || (it.dir ? "tm-dir" : "tm-none"));
      const pct = (it.size / tmTotal * 100).toFixed(1);
      /* 标签规则（照着树图通行做法）：放不下就不写，别让字压到别的块上 */
      const ico = it.dir ? "📁 " : "";   /* 文件夹加个图标：颜色说的是"里面有什么"，图标说的是"这是文件夹" */
      const name = it.w >= 56 && it.h >= 22
        ? ico + tmClip(it.name, Math.floor((it.w - 18) / 7.4) - (it.dir ? 2 : 0)) : "";
      const big = it.w >= 26 && it.h >= 20;          /* 够大才画那圈发丝描边 */
      const sized = it.w >= 78 && it.h >= 46;        /* 尺寸标右下角，够高才不至于和名字挤在一起 */
      let g = `<g class="tm-cell ${cls}" data-i="${i}" data-dir="${it.dir ? 1 : 0}"` +
        ` data-agg="${it.agg ? 1 : 0}" tabindex="0" role="button"` +
        ` aria-label="${esc(it.name)} ${human(it.size)}，占这一层 ${pct}%">` +
        `<rect class="tm-f" x="${it.x}" y="${it.y}" width="${it.w}" height="${it.h}" rx="3"` +
        ` style="--d:${Math.min(i * 18, 400)}ms"></rect>`;
      if (big) {
        g += `<rect class="tm-l" x="${(it.x + 1.5).toFixed(1)}" y="${(it.y + 1.5).toFixed(1)}"` +
          ` width="${Math.max(0, it.w - 3)}" height="${Math.max(0, it.h - 3)}" rx="2"></rect>`;
      }
      if (name) g += `<text class="tm-n" x="${it.x + 9}" y="${it.y + 18}">${esc(name)}</text>`;
      if (sized) g += `<text class="tm-s" x="${it.x + it.w - 9}" y="${it.y + it.h - 8}" text-anchor="end">${human(it.size)}</text>`;
      g += `<title>${esc(it.name)} · ${human(it.size)} · 占这一层 ${pct}%${it.agg ? " · 其余项合在一起" : ""}</title></g>`;
      return g;
    }).join("");
    svg.querySelectorAll("g.tm-cell").forEach((g) => {
      const it = cells[+g.dataset.i];
      const act = () => {
        if (it.agg) { browse(d.path); return; }                 /* 「其余」＝入口：打开这一层清单 */
        if (it.dir) { tmZoom(g, it, () => tmDraw(it.path)); return; }  /* 文件夹：放大镜推进再换内容 */
        browse(d.path);                                          /* 文件：看它所在目录的清单（删除按钮都在那儿） */
      };
      g.onclick = act;
      g.onkeydown = (ev) => { if (ev.key === "Enter" || ev.key === " ") { ev.preventDefault(); act(); } };
      const hotOn = (ev) => { svg.classList.add("tm-hot"); g.classList.add("hot"); tmTip(ev, it, d); };
      const hotOff = () => {
        g.classList.remove("hot");
        svg.classList.remove("tm-hot");
        $("tm-tip").classList.add("hidden");
      };
      g.onmouseenter = g.onmousemove = hotOn;
      g.onmouseleave = g.onblur = hotOff;
      g.onfocus = () => { const b = g.getBoundingClientRect(); hotOn({ clientX: b.left + b.width / 2, clientY: b.top + 4 }); };
    });
  }
  setBadge("treemap", human(d.total || 0));

  const badge = document.querySelector('[data-field="tmcount"]');
  if (badge) {
    badge.textContent = cells.filter((c) => !c.agg).length + " 块" +
      (d.omitted && d.omitted.count ? ` · 其余 ${d.omitted.count} 项并作一块` : "");
  }
  /* 图例只当颜色钥匙用：不把"文件夹"和里面的文件相加（那会重复计数，数字就不诚实了） */
  $("tm-legend").innerHTML =
    `<span class="lg lg-g">可自动清理</span><span class="lg lg-y">需人工判断</span>` +
    `<span class="lg lg-r">谨慎清理</span><span class="lg lg-n">其他文件</span>` +
    `<span class="lg lg-dir">没什么可清的文件夹</span>` +
    `<span class="lg-more">这一层共 ${human(d.total || 0)} · 文件夹的颜色＝里面最主要的档</span>`;

  /* 反向运镜（与 tmZoom 的"放大镜推进"成对）：下钻是镜头推进，回上层就该是镜头拉出——
   * 新内容先摆到放大 1.5 倍的起始帧，强排一次让起始态生效，再摘类让它过渡回原位。
   * transition 只在基态声明：加 tm-back 时 transition:none 直接就位，摘掉时才走过渡。 */
  if (opt && opt.back && !REDUCED) {
    svg.classList.add("tm-back");
    void svg.getBoundingClientRect();
    svg.classList.remove("tm-back");
  }
}

/* ---------- 文件夹浏览（下钻） ---------- */
async function browse(path) {
  const [r, t] = await api("/api/list?path=" + encodeURIComponent(path));
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "打不开"; } })();
    toast("warn", "钻不进去", msg === "path not in scanned tree" ? "这个位置不在本次扫描结果里（可能已被删除或移动）。" : msg);
    return;
  }
  const data = JSON.parse(t);
  $("browser").classList.remove("hidden");
  showPanel("browser", { keepScroll: true });   /* 下钻就切到"文件夹浏览"这一栏 */
  setBadge("browser", data.items.length + (data.total_children > data.items.length ? "/" + data.total_children : "") + " 项");
  /* 面包屑：按段拆分，每段可点 */
  const segs = data.path.split("/").filter(Boolean);
  let crumbs = `<span class="crumb" data-p="">⌂ 扫描根</span>`;
  let acc = "";
  segs.forEach((sg, i) => {
    acc = i === 0 ? sg : acc + "/" + sg;
    crumbs += ` <span class="crumb-sep">›</span> <span class="crumb${i === segs.length - 1 ? " cur" : ""}" data-p="${esc(i === segs.length - 1 ? data.path : acc)}">${esc(sg)}</span>`;
  });
  $("brow-crumbs").innerHTML = crumbs;
  $("brow-crumbs").querySelectorAll(".crumb:not(.cur)").forEach((el) => {
    el.onclick = () => browse(el.dataset.p);
  });
  const up = data.parent;
  let html = data.items.length ? `<table class="top-table">` : `<p class="muted" style="font-size:13px">这个文件夹是空的（或内容都被上面的规则归了灯）。</p>`;
  data.items.forEach((it) => {
    const icon = it.dir ? "📁" : it.trunc ? "🔗" : "📄";
    /* 已经在回收站里的东西，不该再给"移到回收站"按钮（它本来就在那儿） */
    const inBin = /\$recycle\.bin/i.test(it.path);
    const dn = it.dir
      ? ` <button class="ghost-btn mini" data-p="${esc(it.path)}">打开</button>`
      : inBin
        ? ` <span class="sys-tag">已在回收站里</span>`
        : ` <button class="primary-btn mini" data-p="${esc(it.path)}">移到回收站</button>`
          + (it.tier === "green" ? ` <button class="danger-btn mini" data-danger="1" data-p="${esc(it.path)}">永久删除</button>` : "");
    html += `<tr class="rowlink" data-p="${esc(it.dir ? it.path : "")}">` +
      `<td class="sz">${human(it.size)}</td>` +
      `<td class="pt"><span class="ic">${icon}</span> ${esc(it.name)}${it.denied ? ` <span class="sys-tag">无权限</span>` : ""}${it.trunc && !it.dir ? ` <span class="sys-tag">联接</span>` : ""}</td>` +
      `<td class="act">${dn}</td></tr>`;
  });
  if (data.items.length) html += `</table>`;
  if (data.total_children > data.items.length) {
    html += `<p class="muted" style="font-size:12px;margin:6px 0 0">只显示最大的 ${data.items.length} 个（共 ${data.total_children} 项）。</p>`;
  }
  $("brow-body").innerHTML = html;
  $("brow-body").querySelectorAll("tr.rowlink[data-p]").forEach((tr) => {
    if (!tr.dataset.p) return;
    tr.querySelector(".pt").onclick = (e) => { e.stopPropagation(); browse(tr.dataset.p); };
    tr.querySelector(".ic").onclick = (e) => { e.stopPropagation(); browse(tr.dataset.p); };
  });
  $("brow-body").querySelectorAll("button[data-p]").forEach((b) => {
    b.onclick = (e) => {
      e.stopPropagation();
      if (b.classList.contains("ghost-btn")) { browse(b.dataset.p); return; }
      if (!b.dataset.armed) { arm(b); return; }   /* 行内二次确认，不用原生弹窗 */
      disarm(b);
      if (b.dataset.danger === "1") {
        const tr = b.closest("tr");
        const row = tr ? tr.nextElementSibling && tr.nextElementSibling.classList.contains("row-note-row")
                         ? tr : tr : tr;   /* 提示挂在表格行的下一行 */
        purgeRow(row, b, b.dataset.p, b.parentElement);
      } else {
        trashPath(b.dataset.p, b);
      }
    };
  });
  if (up) {
    const upBtn = document.createElement("button");
    upBtn.className = "ghost-btn";
    upBtn.textContent = "↑ 上一级";
    upBtn.style.marginLeft = "8px";
    upBtn.onclick = () => browse(up);
    $("brow-crumbs").appendChild(upBtn);
  }
  $("browser").scrollIntoView({ behavior: "smooth", block: "start" });
}
on("brow-close", "onclick", () => {
  $("browser").classList.add("hidden");
  /* 关掉清单 → 回到进来之前那一栏（通常是空间地图） */
  const back = prevPanel !== "browser" && panelReady(prevPanel) ? prevPanel
    : (panelReady("treemap") ? "treemap" : "scan-entry");
  showPanel(back);
});

/* ---------- 操作回执：右下角弹条，成功那条带"描出来"的对勾 ---------- */
const TICK_SVG = `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4.5 12.6l5 5 10-10.4"/></svg>`;
function toast(kind, title, sub, life) {
  const box = $("toasts");
  if (!box) return null;
  const el = document.createElement("div");
  el.className = "toast " + kind;
  el.style.setProperty("--life", (life || 3600) + "ms");
  const mark = kind === "ok" ? TICK_SVG : kind === "warn" ? "!" : "✕";
  el.innerHTML = `<span class="tmark">${mark}</span><span class="tx">${title}${sub ? `<small>${esc(sub)}</small>` : ""}</span>`;
  box.appendChild(el);
  while (box.children.length > 4) box.firstElementChild.remove(); /* 连点也不会糊一屏 */
  const kill = () => {
    if (el.dataset.out) return;
    el.dataset.out = "1";
    el.classList.add("out");
    setTimeout(() => el.remove(), 320);
  };
  const timer = setTimeout(kill, life || 3600);
  el.onclick = () => { clearTimeout(timer); kill(); };
  return el;
}

/* ---------- 行内二次确认 ----------
 * 为什么不用原生 confirm()：Chrome/Edge 在用户连续确认几次后会给出"阻止此页面创建更多对话框"，
 * 一旦被勾上，之后**所有** confirm 都静默返回 false —— 用户看到的就是"点删除没有任何反应"。
 * 这是真踩过的坑，所以行级删除一律改成"按钮自己变一下、再点一次才算数"。 */
const ARM_LABEL = "再点一次确认";

/* 行内就地回执：结果直接写在这一行里。
 * 右下角的 toast 容易被忽略（用户的原话是"点了没反应"），所以关键结论必须在行内可见。 */
function rowNote(row, kind, text) {
  if (!row) return null;
  if (row.tagName === "TR") {          /* 表格行里不能塞 div，另起一行放提示 */
    let n = row.nextElementSibling;
    if (!n || !n.classList.contains("row-note-row")) {
      n = document.createElement("tr");
      n.className = "row-note-row";
      n.innerHTML = '<td colspan="3"></td>';
      row.parentNode.insertBefore(n, row.nextSibling);
    }
    n.firstElementChild.className = "row-note " + kind;
    n.firstElementChild.textContent = text;
    return n;
  }
  let n = row.querySelector(".row-note");
  if (!n) {
    n = document.createElement("div");
    n.className = "row-note";
    row.appendChild(n);
  }
  n.className = "row-note " + kind;
  n.textContent = text;
  return n;
}
function clearRowNote(row, kind) {
  if (!row) return;
  if (row.tagName === "TR") {
    const n = row.nextElementSibling;
    if (n && n.classList.contains("row-note-row") && (!kind || n.firstElementChild.classList.contains(kind)))
      n.remove();
    return;
  }
  const n = row.querySelector(".row-note");
  if (n && (!kind || n.classList.contains(kind))) n.remove();
}

function disarm(btn) {
  if (!btn || !btn.dataset.armed) return;
  delete btn.dataset.armed;
  btn.textContent = btn.dataset.orig || "移到回收站";
  btn.classList.remove("armed");
  clearTimeout(btn._disarmTimer);
  const row = btn.closest(".sub-row, tr");
  clearRowNote(row, "arm");
}
function arm(btn) {
  btn.dataset.armed = "1";
  btn.dataset.orig = btn.dataset.orig || btn.textContent;
  btn.textContent = ARM_LABEL;
  btn.classList.add("armed");
  const row = btn.closest(".sub-row, tr");
  /* 大目录先说清楚：回收站是按文件搬的，几万个文件要搬很久。
   * 这时候"只清没被占用的文件"往往又快又够用，直接把这条路摆出来。 */
  if (btn.dataset.danger === "1") {
    /* 永久删除：把"不可恢复"这四个字写在按钮旁边，不能只靠按钮颜色 */
    rowNote(row, "bad", `永久删除【不走回收站，删了就找不回来了】。这里约 `
      + `${(parseInt((row && row.dataset.files) || "0", 10) || 0).toLocaleString()} 个文件，`
      + `点下去直接释放空间。想反悔只能趁现在——再点一次这个按钮才真的删。`);
    clearTimeout(btn._disarmTimer);
    btn._disarmTimer = setTimeout(() => disarm(btn), 8000);
    return;
  }
  const files = parseInt((row && row.dataset.files) || "0", 10);
  if (files > BIG_DIR_FILES) {
    rowNote(row, "arm", `再点一次就删除（几秒内有效）。这里约 ${files.toLocaleString()} 个文件，`
      + `整目录搬进回收站要 ${estTrashTime(files)}——回收站要为每个文件登记原大小，快不了。`
      + `只想腾空间的话，「只清里面没被占用的文件」几秒就行（正在用的自动跳过）。`);
    offerIdle(row, files);
  } else {
    rowNote(row, "arm", "再点一次这个按钮就删除（4 秒内有效，防误点）");
  }
  clearTimeout(btn._disarmTimer);
  btn._disarmTimer = setTimeout(() => disarm(btn), 7000); /* 字多了，给长一点的阅读时间 */
}

const BIG_DIR_FILES = 2000;   /* 超过这个数就算"大目录"，先提醒 */

/* 整目录移进回收站的耗时估算。
 * 实测（同机 NTFS）：回收站约 0.13 毫秒/文件、永久删除约 0.09 毫秒/文件——两者都与
 * **文件个数**成正比，跟用哪个 API 无关。（回收站其实是把整个文件夹当一条记录搬一次，
 * 但为了在回收站里显示"原始大小"，它要逐个文件 stat 一遍，这段才是大头。）
 * 所以"删得慢"不是实现问题，是文件太多；提前把预计时间说出来，用户就不会以为卡死了。 */
function estTrashTime(files) {
  const s = files * 0.00013;
  if (s < 3) return "几秒";
  if (s < 60) return `约 ${Math.round(s)} 秒`;
  return `约 ${Math.round(s / 60)} 分钟`;
}

/* 在行内摆一个"只清没被占用的文件"入口（大目录提示 / 删除失败时都用它） */
function offerIdle(row, files) {
  if (!row || row.tagName === "TR" || row.querySelector(".row-tools")) return;
  const path = row.dataset.path;
  if (!path) return;
  const tools = document.createElement("div");
  tools.className = "row-tools";
  const idleBtn = document.createElement("button");
  idleBtn.className = "primary-btn mini";
  idleBtn.textContent = "只清里面没被占用的文件";
  idleBtn.title = "把目录里没人用的文件挪进回收站，正在用的自动跳过；比整目录删除快很多。";
  twoStep(idleBtn, async () => {
    const r = await doTrashIdle(path, (sec) => rowNote(row, "arm", `正在清理…已等 ${sec} 秒`));
    if (r.ok) {
      rowNote(row, "ok", `已清掉 ${r.moved} 个文件 · 约 ${human(r.bytes)}` +
        (r.skipped ? `；${r.skipped} 个正被占用已跳过。` : "。") + "点「↻ 重新扫描」刷新数字。");
      tools.remove();
    } else {
      rowNote(row, "bad", r.error || "里面的文件全都正被程序占用。");
    }
  });
  tools.appendChild(idleBtn);
  row.appendChild(tools);
}
/* 两段式点击包装：第一次点=拉栓，第二次点=执行 */
function twoStep(btn, run) {
  btn.onclick = (e) => {
    e.stopPropagation();
    if (!btn.dataset.armed) { arm(btn); return; }
    disarm(btn);
    /* 处理函数里任何异常都要变成一条看得见的回执——静默失败最让人抓狂 */
    Promise.resolve().then(run)
      .catch((err) => toast("bad", "操作没能执行", String(err && err.message ? err.message : err)));
  };
}

/* 删除唯一入口：提交作业 → 轮询结果 → 按 code 分流回执。
 * 为什么不是"一次请求拿到结果"：删大目录（AppData\Local\Temp 那种）要几十秒，
 * 而 HTTP 是单线程的——一次请求等到底，整页在这几十秒里都是死的，用户就说"点了没反应"。
 * 现在服务端立刻回 202，页面每 0.4 秒问一次进度，期间还能照常显示"已等 N 秒"。 */
async function waitTrashJob(onTick) {
  const t0 = Date.now();
  for (;;) {
    await new Promise((r) => setTimeout(r, 400));
    let d = null;
    try {
      const [, txt] = await api("/api/trash-status");
      d = JSON.parse(txt);
    } catch (e) { d = null; }
    if (!d) { if (Date.now() - t0 > 4000) return { code: "offline", error: "程序没响应了。" }; continue; }
    if (!d.busy) return d;
    if (onTick) onTick(Math.round((Date.now() - t0) / 1000));
  }
}

async function doTrash(path, onTick) {
  const name = String(path).split("/").pop() || path;
  let r, t;
  try {
    [r, t] = await api("/api/trash", {
      method: "POST", headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ path }),
    });
  } catch (err) {
    toast("bad", "请求没能发出去", "黑窗可能被关掉了——重新打开 cmchen Sonar 即可恢复。");
    return { ok: false, code: "offline" };
  }
  let d = {};
  try { d = JSON.parse(t); } catch (e) { d = {}; }
  if (r.status === 202) d = await waitTrashJob(onTick);      /* 真正干活的是后台线程 */
  const code = d.code || (r.ok ? "ok" : "fail");
  if (code === "running") return { ok: false, code: "running" };
  /* 成败必须以作业的最终 code 为准——202 只代表"收下了"，不代表"删成了"。
   * （这里原来判的是提交响应 r.ok，于是 busy/partial 这些失败结果一路被当成成功回执，
   *   失败分支全是死代码：行标掉了、东西还在。） */
  if (code === "stuck") {
    toast("bad", "这条删除卡住了", d.error || "作业超过 10 分钟没完成，已放弃等待，可以重新提交。", 6500);
    return { ok: false, code, msg: d.error || "", holders: d.holders || [] };
  }
  if (r.ok && code === "ok") {
    toast("ok", `已移入回收站 · <b>${esc(name)}</b>`,
      "需要还原就去系统回收站；点「↻ 重新扫描」刷新上面的数字。", 4200);
  } else if (code === "gone") {
    toast("warn", "这条已经不用再删了", "它已经不在了——刚才删过，或已被移走。", 3600);
  } else if (code === "noready" || code === "outside") {
    /* 这两类说明页面和程序的状态对不上，不能只弹个小条就算了 */
    showTopAlert(STALE_HINT);
    toast("warn", code === "outside" ? "这个路径不在本次扫描范围内" : "先扫一次再删",
          d.error || "", 5200);
  } else if (code !== "cancel") {
    const bad = code === "busy" || code === "norecycle" || code === "fail" || code === "offline";
    /* 后台问出来的"是谁占着它"（Restart Manager，只查不杀）——直接写进标题，用户才知道关哪个。
     * 进程显示名来自系统接口（可被本机进程自定义），title 走 innerHTML：先转义再拼，
     * 防"名字里带标签"把提示框变成注入点（sub 里也用它，一并走转义后的文本）。 */
    const who = (d.holders && d.holders.length) ? d.holders.slice(0, 2).join("、") : "";
    const whoTxt = esc(who);
    const title = code === "partial" ? "只删掉了一部分"
      : code === "busy" ? (who ? `没能删除：${whoTxt} 正占着它` : "没能删除：它正被占用")
      : code === "norecycle" ? "这块盘上的回收站用不了"
      : code === "toolong" ? "路径太长，系统接口删不动"
      : code === "noready" ? "先扫一次再删"
      : code === "outside" ? "这个路径不在本次扫描范围内"
      : code === "offline" ? "程序没响应了"
      : "没能移到回收站";
    const sub = who
      ? `关掉 ${whoTxt} 再点一次就行；文件没被动过（删除只进回收站）。`
      : `${d.error || "未知原因"}（${name}）`;
    toast(bad ? "bad" : "warn", title, sub, 5600);
  }
  return { ok: r.ok && code === "ok", code, status: r.status, msg: d.error || "", holders: d.holders || [] };
}

/* 整体删不掉时的第二选择：只把目录里"没被占用的文件"逐个挪走。
 * 系统 Temp 这类目录整体永远删不掉（总有几个文件被程序占着），但里面大部分文件早就没人用了。 */
async function doTrashIdle(path, onTick) {
  let r, t;
  try {
    [r, t] = await api("/api/trash-idle", {
      method: "POST", headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ path }),
    });
  } catch (err) {
    toast("bad", "请求没能发出去", "黑窗可能被关掉了——重新打开 cmchen Sonar 即可恢复。");
    return { ok: false };
  }
  let d = {};
  try { d = JSON.parse(t); } catch (e) { d = {}; }
  if (r.status === 202) d = await waitTrashJob(onTick);
  if (d.code === "ok") {
    toast("ok", `清掉 ${d.moved} 个文件 · 约 ${human(d.bytes)}`,
      d.skipped ? `另有 ${d.skipped} 个正被程序占用、已跳过；关掉那些程序后再清一次能再腾一些。`
                : "该目录里能挪走的都挪走了。", 6000);
  } else {
    toast("bad", d.error || "一个都没能挪走", "里面的文件全都正被程序占用着。", 6000);
  }
  return Object.assign({ ok: d.code === "ok" }, d);
}

/* 删除失败后，把"下一步能做什么"直接摆在这一行里——用户不该自己去想办法 */
function addRecovery(row, box, path, res) {
  const box2 = box || row.querySelector(".t-actions") || row;
  const who = (res.holders && res.holders.length) ? res.holders.slice(0, 2).join("、") : "";
  rowNote(row, res.code === "norecycle" || res.code === "toolong" ? "warn" : "bad",
          who ? `是 ${who} 占着它——关掉那个程序再点一次（文件没被动过）。` : (res.msg || "没能删除。"));
  if (row.querySelector(".row-tools")) return;
  const tools = document.createElement("div");
  tools.className = "row-tools";
  const openBtn = document.createElement("button");
  openBtn.className = "ghost-btn mini";
  openBtn.textContent = "打开位置看一眼";
  openBtn.onclick = (e) => { e.stopPropagation(); api("/api/open?path=" + encodeURIComponent(path)); };
  tools.appendChild(openBtn);
  row.appendChild(tools);
  if ((res.code === "busy" || res.code === "partial") && row.dataset.dir === "1") offerIdle(row);
}

/* 删除的完整流程：拉栓 → 执行 → 结果写进这一行（行内可见）+ 右下角回执 */
async function deleteRow(row, btn, path, actBox) {
  /* 先立刻给一句"正在删除"，并随秒数更新——大目录的回收站操作真的很慢，
   * 没有这句"还在动"的证据，用户只会得出"点了没反应"的结论。 */
  rowNote(row, "arm", "正在删除…（目录大的话要等几十秒，页面不会卡，别关）");
  const res = await doTrash(path, (sec) => rowNote(row, "arm", `正在删除…已等 ${sec} 秒（目录大的话正常，别关页面）`));
  const box = actBox || row.querySelector(".t-actions") || row;
  if (res.ok) {
    clearRowNote(row);
    markRowDone(row, btn, box);
    rowNote(row, "ok", "已进回收站——想还原就去系统回收站；点「↻ 重新扫描」刷新数字。");
  } else if (res.code === "gone") {
    /* 已经不在了：这行不用再删，把按钮收掉，免得用户反复点 */
    if (btn) btn.remove();
    row.classList.add("done");
    if (!box.querySelector(".act-done")) {
      const chip = document.createElement("span");
      chip.className = "act-done swept";
      chip.textContent = "已经不在了";
      box.appendChild(chip);
    }
    rowNote(row, "muted", "它已经不在了（刚才删过，或已被移走）。点「↻ 重新扫描」刷新清单。");
  } else if (res.code !== "cancel" && res.code !== "offline") {
    addRecovery(row, box, path, res);
  }
  return res;
}

/* 删掉一处之后，把"在它底下"的其他行也标掉。
 * 类别卡里同时列出父目录和它的子目录是很常见的（同一条规则在不同深度命中），
 * 删了父目录，子项那些行就都失效了——不标掉的话用户再点就是"路径不存在"，
 * 看起来就像程序坏了。 */
function sweepNested(removedPath) {
  const pre = String(removedPath).replace(/\/+$/, "") + "/";
  let n = 0;
  document.querySelectorAll(".sub-row[data-path]").forEach((row) => {
    const p = row.dataset.path;
    if (!p || p === removedPath || p.indexOf(pre) !== 0 || row.classList.contains("done")) return;
    row.classList.add("done", "settling");
    const btn = row.querySelector(".t-actions button");
    if (btn) btn.remove();
    const box = row.querySelector(".t-actions") || row;
    if (!box.querySelector(".act-done")) {
      const chip = document.createElement("span");
      chip.className = "act-done swept";
      chip.textContent = "随上一处一起清掉了";
      box.appendChild(chip);
    }
    setTimeout(() => row.classList.remove("settling"), 760);
    n++;
  });
  return n;
}

/* 删除成功后的统一收尾：按钮换成对勾胶囊、整行压暗、一道绿光扫过 */
function markRowDone(row, btn, actBox) {
  if (btn) btn.remove();
  row.classList.add("done", "settling");
  const chip = document.createElement("span");
  chip.className = "act-done";
  chip.innerHTML = `<svg viewBox="0 0 24 24" width="12" height="12" aria-hidden="true"><path d="M4.5 12.6l5 5 10-10.4" fill="none" stroke="currentColor" stroke-width="3" stroke-linecap="round" stroke-linejoin="round"/></svg>已进回收站`;
  (actBox || row).appendChild(chip);
  setTimeout(() => row.classList.remove("settling"), 760);
  const sub = row.dataset.path;
  if (sub) sweepNested(sub);
  return chip;
}

/* 永久删除：唯一不进回收站的动作，只在绿灯上给。
 * 服务端还有一道白名单（按扫描结果判灯），前端这个按钮只是"把入口摆在看得见的地方"。 */
async function doPurge(path, onTick) {
  let r, t;
  try {
    [r, t] = await api("/api/purge", {
      method: "POST", headers: { "Content-Type": "application/json" },
      body: JSON.stringify({ path }),
    });
  } catch (err) {
    toast("bad", "请求没能发出去", "黑窗可能被关掉了。");
    return { ok: false };
  }
  let d = {};
  try { d = JSON.parse(t); } catch (e) { d = {}; }
  if (r.status === 202) d = await waitTrashJob(onTick);
  if (d.code === "ok") {
    toast("ok", `已永久删除 ${d.moved} 个文件 · 释放约 ${human(d.bytes)}`,
      "这部分空间已经真正释放（不经过回收站，无法找回）。点「↻ 重新扫描」刷新数字。", 6000);
  } else {
    toast("bad", d.code === "partial" ? "删掉了一部分" : "没能永久删除",
      d.error || "里面的内容正被程序占用。", 6000);
  }
  return Object.assign({ ok: d.code === "ok" || d.code === "partial" }, d);
}

async function purgeRow(row, btn, path, actBox) {
  rowNote(row, "arm", "正在永久删除…（直接释放空间，不经过回收站）");
  const res = await doPurge(path, (sec) => rowNote(row, "arm", `正在永久删除…已等 ${sec} 秒`));
  const box = actBox || row.querySelector(".t-actions") || row;
  if (res.ok) {
    if (btn) btn.remove();
    row.classList.add("done", "settling");
    if (!box.querySelector(".act-done")) {
      const chip = document.createElement("span");
      chip.className = "act-done";
      chip.textContent = `已永久删除 · 释放 ${human(res.bytes || 0)}`;
      box.appendChild(chip);
    }
    rowNote(row, "ok", "已永久删除，空间已释放（不经回收站、无法找回）。点「↻ 重新扫描」刷新数字。");
    setTimeout(() => row.classList.remove("settling"), 760);
    if (row.dataset.path) sweepNested(row.dataset.path);
  } else if (res.code === "gone") {
    if (btn) btn.remove();
    row.classList.add("done");
    rowNote(row, "muted", "它已经不在了。");
  } else if (res.code !== "cancel") {
    addRecovery(row, box, path, res);
  }
  return res;
}

/* 兼容旧调用（下钻面板里的文件行） */
async function trashPath(path, btn) {
  const row = btn.closest("tr") || btn.parentElement;
  const res = await deleteRow(row, btn, path);
  if (res.ok) sweepNested(path);
  return res;
}

/* 重复文件明细：每组一张折叠卡，首份标「建议保留」，其余可逐个移到回收站 */
function renderDup(rep) {
  document.querySelector('[data-field="dupcount"]').textContent =
    rep.dup.groups > 0 ? `共 ${rep.dup.groups} 组 · 处理掉最多可省约 ${human(rep.dup_waste)}` : "";
  const body = $("dup-body");
  body.innerHTML = "";
  /* 云/离线文件被跳过了（读它们要联网）：结果可能因此少了它们——两个分支都要留痕 */
  const skipped = rep.dup_offline > 0
    ? `<p class="muted" style="font-size:12.5px;margin:4px 0">☁ 本轮跳过了 <b>${rep.dup_offline}</b> 个云端/离线文件（读它们会触发联网下载，未参与比对——需要比对就把文件设为「始终保留在此设备上」再重扫）。</p>`
    : "";
  if (!rep.dup.groups) {
    body.innerHTML = skipped + `<p class="muted" style="font-size:13px;margin:4px 0">这次扫描没发现重复文件。</p>`;
    return;
  }
  body.innerHTML = skipped;
  (rep.dup.items || []).forEach((grp) => {
    const d = document.createElement("details");
    d.className = "tier-item";
    const waste = grp.size * (grp.members.length - 1);
    const memPath = (m) => (typeof m === "string" ? m : m && m.path) || "";
    const base0 = memPath(grp.members[0]).split("/").pop() || "文件";
    d.innerHTML = `<summary><span class="t-label">同内容 × ${grp.members.length} 份（${esc(base0)}）</span>` +
      `<span class="t-size">约 ${human(grp.size)} / 份 · 可省 ${human(waste)}</span></summary>` +
      `<div class="t-body"><div class="sub-list"></div></div>`;
    const list = d.querySelector(".sub-list");
    const rowByPath = new Map();   /* 组级动作要逐行更新，所以先把行与按钮记下来 */
    grp.members.forEach((m, i) => {
      const p = memPath(m);
      const row = document.createElement("div");
      row.className = "sub-row";
      row.dataset.path = p;
      const info = document.createElement("span");
      info.className = "sub-info";
      const keep = i === 0 ? ` <span class="keep-tag">建议保留</span>` : "";
      const parentDir = p.slice(0, p.lastIndexOf("/"));
      info.innerHTML = `<span class="sub-size">${human(grp.size)}</span>` +
        ` <span class="p" title="${esc(p)}">📄 ${esc(p)}</span>${keep}`;
      info.style.cursor = "pointer";
      info.title = "点开看它所在的文件夹";
      info.onclick = () => browse(parentDir);
      row.appendChild(info);
      const act = document.createElement("span");
      act.className = "t-actions";
      if (i > 0) {
        const btn = document.createElement("button");
        btn.className = "primary-btn";
        btn.textContent = "移到回收站";
        btn.title = "组内还有别的副本，删这份不影响使用";
        twoStep(btn, () => deleteRow(row, btn, p, act));
        act.appendChild(btn);
        rowByPath.set(p, { row, btn, act });
      } else {
        const hint = document.createElement("span");
        hint.className = "muted";
        hint.style.fontSize = "12px";
        hint.textContent = "保留这份";
        act.appendChild(hint);
      }
      row.appendChild(act);
      list.appendChild(row);
    });
    /* 组级动作：一次把多余的副本都挪进回收站，只留第一份（被占用的自动跳过，照样只进回收站） */
    const extras = grp.members.map((m, i) => ({ p: memPath(m), i })).filter((x) => x.i > 0 && x.p);
    if (extras.length > 0) {
      const bar = document.createElement("div");
      bar.className = "dup-bulk";
      const bulk = document.createElement("button");
      bulk.className = "primary-btn mini";
      const label = `整组只留一份（清掉 ${extras.length} 份 · 约省 ${human(waste)}）`;
      bulk.textContent = label;
      bulk.title = "把这一组里多余的副本一次挪进回收站，只保留第一份；被占用的会自动跳过。";
      twoStep(bulk, async () => {
        bulk.disabled = true;
        let moved = 0, skipped = 0;
        for (let k = 0; k < extras.length; k++) {
          const p = extras[k].p;
          bulk.textContent = `整组处理中… ${k + 1}/${extras.length}`;
          const ent = rowByPath.get(p);
          const res = ent ? await deleteRow(ent.row, ent.btn, p, ent.act) : await doTrash(p);
          if (res.ok || res.code === "gone") moved++; else if (res.code !== "cancel") skipped++;
        }
        bulk.disabled = false;
        bulk.textContent = label;
        if (skipped) toast("warn", `整组处理完：挪走 ${moved} 份，${skipped} 份被占用跳过`,
                           "关掉占用它们的程序后再点一次；点「↻ 重新扫描」刷新数字。", 6000);
        else toast("ok", `整组处理完：已挪走 ${moved} 份`, `约省 ${human(waste)}；想还原就去系统回收站。点「↻ 重新扫描」刷新数字。`, 6000);
      });
      bar.appendChild(bulk);
      d.querySelector(".t-body").prepend(bar);
    }
    body.appendChild(d);
  });
  if (rep.dup.groups > (rep.dup.items || []).length) {
    const more = document.createElement("p");
    more.className = "muted";
    more.style.fontSize = "12px";
    more.textContent = `列表只展开最大的 ${rep.dup.items.length} 组（都是能省最多的），其余 ${rep.dup.groups - rep.dup.items.length} 组更小。`;
    body.appendChild(more);
  }
}

function renderAdvice(rep) {
  const g = rep.tiers.green, y = rep.tiers.yellow, rr = rep.tiers.red;
  $("advice-lead").textContent =
    `最可动的空间来自下面几处；先清不打紧的，再自己拿主意的，别碰别手动删的。`;
  const items = [];
  if (g.total > 0) items.push(`先清 🟢 <b>${g.items.length} 项可自动清理</b>（约 ${human(g.total)}）——都是缓存临时文件，删了也不心疼。`);
  if (y.total > 0) items.push(`🟡 <b>${y.items.length} 项</b>（约 ${human(y.total)}）点开「打开位置」亲眼看一眼再决定。`);
  if (rr.total > 0) items.push(`🔴 <b>${rr.items.length} 项</b>（约 ${human(rr.total)}）是软件本体或数据，<b>别手动删</b>，按卡片里的正规途径走。`);
  if (rep.dup_waste > 0) items.push(`发现 <b>${rep.dup.groups} 组重复文件</b>，同一份内容存了好几遍，处理掉最多再省约 <b>${human(rep.dup_waste)}</b>。`);
  if (!items.length) items.push("这次扫描没发现可清理的内容，空间很干净。");
  $("advice-list").innerHTML = items.map((s) => `<li>${s}</li>`).join("");
  const note = $("denied-note");
  if (rep.stats.denied || rep.stats.truncated || rep.stats.excluded) {
    note.classList.remove("hidden");
    note.textContent = "小字：有些地方权限不够或属于系统联接，已自动跳过，不影响上面的结论。";
  } else note.classList.add("hidden");
}

let openedOnce = false;   /* 三盏灯里只自动展开第一张卡，免得一屏全摊开 */

function tierCard(tier, item, autoOpen) {
  const tpl = $("tpl-tier-item");
  const node = tpl.content.cloneNode(true);
  const q = (f) => node.querySelector(`[data-field="${f}"]`);
  q("label").textContent = item.label;
  q("size").textContent = `约 ${human(item.size)}`;
  q("what").textContent = item.what;
  q("can_delete").textContent = item.can_delete;
  q("consequence").textContent = item.consequence;
  q("how").textContent = item.how;
  const box = node.querySelector(".tier-item");
  box.classList.add("tier-" + tier);
  /* 折叠行右侧的胶囊：把"点开能做什么"直接写在脸上，别只留一个 ▸ 让用户猜；
   * 展开后文案跟着翻成"收起"，让用户知道再点一下能收回去 */
  const places = (item.top || []).length;
  const hint = q("hint");
  const setHint = () => {
    if (box.open) hint.textContent = places ? `收起（${places} 处）` : "收起";
    else hint.textContent = places
      ? (tier === "green" ? `点开 · ${places} 处可直接清理` : `点开 · ${places} 处可查看`)
      : "点开看能不能删";
  };
  box.addEventListener("toggle", setHint);

  /* 子项：该类别下最大的具体目录，一处一行，一行一个动作 */
  const list = q("sublist");
  (item.top || []).forEach((sub) => {
    const row = document.createElement("div");
    row.className = "sub-row";
    row.dataset.path = sub.path;   /* 删除后据此把"在它底下"的其他行一起标掉 */
    if (sub.files) row.dataset.files = sub.files;
    if (sub.dir) row.dataset.dir = "1";   /* 只有目录才谈得上"只清里面没被占用的文件" */
    const info = document.createElement("span");
    info.className = "sub-info";
    info.innerHTML = `<span class="sub-size">${human(sub.size)}</span>` +
      (sub.files ? ` <span class="sub-count">${sub.files.toLocaleString()} 项</span>` : "") +
      ` <span class="p" title="${esc(sub.path)}">${sub.dir === 0 ? "📄" : "📂"} ${esc(sub.path)}</span>`;
    info.style.cursor = "pointer";
    info.title = "点开看这个文件夹里面";
    info.onclick = () => browse(sub.path);
    row.appendChild(info);
    const act = document.createElement("span");
    act.className = "t-actions";
    const trashBtn = document.createElement("button");
    trashBtn.className = "primary-btn act-trash";
    trashBtn.textContent = "移到回收站";
    const openBtn = document.createElement("button");
    openBtn.className = "ghost-btn act-open";
    openBtn.textContent = "打开位置";
    if (tier === "green") {
      act.appendChild(trashBtn);
      twoStep(trashBtn, () => deleteRow(row, trashBtn, sub.path, act));
      /* 绿灯才给"永久删除"：不经过回收站、立刻释放空间（服务端按扫描结果二次把关） */
      const purgeBtn = document.createElement("button");
      purgeBtn.className = "danger-btn act-purge";
      purgeBtn.dataset.danger = "1";
      purgeBtn.textContent = "永久删除";
      purgeBtn.title = "不走回收站，直接释放空间；不可恢复。只对绿灯（可再生的缓存/临时文件）开放。";
      act.appendChild(purgeBtn);
      twoStep(purgeBtn, () => purgeRow(row, purgeBtn, sub.path, act));
    } else if (tier === "yellow") {
      act.appendChild(openBtn);
      openBtn.onclick = () => api("/api/open?path=" + encodeURIComponent(sub.path));
    } else {
      const hint = document.createElement("span");
      hint.className = "muted";
      hint.style.fontSize = "12px";
      hint.textContent = "不提供删除按钮，走上面的正规途径";
      act.appendChild(hint);
    }
    row.appendChild(act);
    list.appendChild(row);
  });
  if (item.more_places > 0) {
    q("more").textContent = `还有 ${item.more_places} 处更小的（合计约 ${human(item.more_size)}），都是同类东西，想清理从上面大的下手就行。`;
  }
  if (autoOpen) {
    box.open = true;
    box.classList.add("nudge");
    setTimeout(() => box.classList.remove("nudge"), 4800);
  }
  setHint();   /* 在 autoOpen 定下初始开合状态之后再落文案 */
  return node;
}

/* 绿灯一键清理：把这一档下所有位置逐个移进回收站。
 * 为什么只做"移到回收站"而不顺带做永久删除：一键批量做不可逆的事太危险，
 * 永久删除那个入口仍旧只挂在单行上（服务端还有一道"只放行绿灯单文件"的白名单）。
 * 复用单行删除的 deleteRow，所以每一行都会实时给出"正在删除 / 已进回收站 / 被谁占着"。 */
function greenBulkBar(items, total) {
  const places = [];
  items.forEach((it) => (it.top || []).forEach((sub) => { if (sub.path) places.push(sub.path); }));
  if (!places.length) return null;
  const bar = document.createElement("div");
  bar.className = "bulk-bar";
  const btn = document.createElement("button");
  btn.className = "primary-btn mini";
  const label = `一键清理绿灯（${places.length} 处 · 约 ${human(total)}）`;
  btn.textContent = label;
  btn.title = "把绿灯下的这些位置逐个移进回收站（想还原就去系统回收站）；被程序占用的会自动跳过。";
  twoStep(btn, async () => {
    btn.disabled = true;
    /* 行是卡片渲染出来的，先按路径建一次索引，删除时才能顺手把对应那一行也标掉 */
    const rowOf = new Map();
    document.querySelectorAll(".sub-row[data-path]").forEach((r) => rowOf.set(r.dataset.path, r));
    let moved = 0, skipped = 0;
    for (let k = 0; k < places.length; k++) {
      btn.textContent = `清理中… ${k + 1}/${places.length}（目录大的话要等）`;
      const p2 = places[k];
      const row = rowOf.get(p2);
      const act = row ? row.querySelector(".t-actions") : null;
      const res = (row && act) ? await deleteRow(row, null, p2, act) : await doTrash(p2);
      if (res && (res.ok || res.code === "gone")) moved++;
      else if (res && res.code !== "cancel") skipped++;
    }
    btn.disabled = false;
    btn.textContent = label;
    if (skipped) {
      toast("warn", `绿灯清理完：挪走 ${moved} 处，${skipped} 处没动`,
            "多半是被程序占用着——关掉它们再点一次；点「↻ 重新扫描」刷新数字。", 6500);
    } else {
      toast("ok", `绿灯清理完：已挪走 ${moved} 处`,
            "全在系统回收站里，想还原随时可以。点「↻ 重新扫描」刷新数字。", 6000);
    }
  });
  bar.appendChild(btn);
  return bar;
}

function renderTiers(rep) {
  openedOnce = false;   /* 重扫后重新演示一次"第一张卡默认展开" */
  const heads = {
    green: ["🟢 可自动清理（缓存/临时文件，可再生）", "green"],
    yellow: ["🟡 需人工判断（可能是你要的东西）", "yellow"],
    red: ["🔴 谨慎清理（建议走正规途径，别手动删）", "red"],
  };
  ["green", "yellow", "red"].forEach((tier) => {
    const box = $("tier-" + tier);
    const items = rep.tiers[tier].items || [];
    const [title] = heads[tier];
    if (!items.length) {
      box.innerHTML = `<div class="tier-head muted" style="opacity:.6">${title} · 这次没有</div>`;
      return;
    }
    const total = rep.tiers[tier].total;
    box.innerHTML = `<div class="tier-head">${title} <span class="count-badge">${items.length} 项 · 约 ${human(total)}</span></div>`;
    /* 绿灯是唯一"删了不心疼"的一档，给一个一键清完整档的入口（黄/红不给：
     * 那两档本来就要用户自己逐个拿主意，批量按钮只会变成误点放大器） */
    if (tier === "green") {
      const bar = greenBulkBar(items, total);
      if (bar) box.appendChild(bar);
    }
    items.forEach((it, i) => {
      /* 第一张卡默认展开：用户第一眼就看到"展开后长什么样"（下面有什么按钮、有哪些位置），
       * 不用去猜 ▸ 能不能点。同时箭头自己跳动几下，把"这里可以点"演出来。 */
      const first = i === 0 && !openedOnce;
      if (first) openedOnce = true;
      box.appendChild(tierCard(tier, it, first));
    });
  });
}

/* 心跳：页面活着每 5 秒报平安；关闭/离开时发告别信。服务端发现心跳消失或收到告别信
 * → 自动清理本次运行并退出（黑色小窗自己关掉；程序本体不写临时文件——界面渲染由系统
 * WebView2 负责，其浏览痕迹在下次启动前自动清理，见 appwin.c）。 */
const BYE = "/api/bye" + (TOKEN ? "?t=" + TOKEN : "");   /* 告别信走查询参数：sendBeacon 加不了请求头 */
setInterval(() => { api("/api/ping", { keepalive: true }).catch(() => {}); }, 5000);
window.addEventListener("pagehide", () => { navigator.sendBeacon(BYE); });
window.addEventListener("beforeunload", () => { navigator.sendBeacon(BYE); });

/* 页面加载时恢复现场：服务端已有完成的扫描就直接出报告，正在扫就接上进度 */
(async () => {
  try {
    const [r0, t] = await api("/api/status");
    if (r0 && r0.status === 403) {
      /* 令牌校验没过：页面自己修不了，但必须把"为什么什么都没有"和"怎么办"说清楚 */
      const e = document.getElementById("brow-body");
      if (e) e.innerHTML = "";
      showTopAlert(STALE_HINT);
      document.querySelector(".entry-sub").textContent =
        "这个页面现在连不上程序（令牌校验没过）。回到黑色小窗重新打开地址，或重新双击程序即可。";
      return;
    }
    const st = JSON.parse(t);
    if (st.phase === "ready") { loadReport(); return; }
    if (st.phase === "scanning" || st.phase === "dedup") {
      $("progress-card").classList.remove("hidden");
      showPanel("progress-card");
      pollStatus();
    }
    if (st.phase === "error") {
      /* 上次是扫到一半出错的：在开始屏如实说一句，别让人对着空面板猜 */
      toast("bad", "上一次扫描出错了", (st.error || "未知原因") + "——重新选一种扫描方式再试。", 6000);
    }
  } catch (e) { document.title = "ERR:" + (e && e.message ? e.message : e); /* 临时调试 */ }
})();

/* 重新扫描：用与上次相同的模式/范围再跑一遍（删完东西刷新数字用）
 * 这个按钮现在有两处（侧栏底部 + 执行建议栏里），走同一个函数，别只修一处 */
const rescanNow = () => {
  if (!lastScan) { show("rescan", false); return; }
  startScan(lastScan.mode, lastScan.root);
};
on("rescan", "onclick", rescanNow);
on("side-rescan", "onclick", rescanNow);

/* ---------- 沉浸编排：滚动逐卡进场 + 模式卡 3D 微倾 ---------- */
(() => {
  try {
    const cards = [...document.querySelectorAll("main .card")];
    cards.forEach((c) => c.classList.add("reveal")); /* JS 注入才隐藏：脚本失效内容照常显示 */
    const io = new IntersectionObserver((es) => {
      es.forEach((e) => {
        if (!e.isIntersecting) return;
        e.target.style.setProperty("--d", (cards.indexOf(e.target) % 3) * 0.09 + "s"); /* 同屏相邻卡交错 */
        e.target.classList.add("in");
        io.unobserve(e.target);
      });
    }, { threshold: 0.1 });
    cards.forEach((c) => io.observe(c));
  } catch (e) {
    document.querySelectorAll("main .card").forEach((c) => c.classList.remove("reveal")); /* 兜底直出 */
  }
  if (!REDUCED && matchMedia("(hover: hover)").matches) {
    document.querySelectorAll(".mode-btn").forEach((b) => {
      b.addEventListener("mousemove", (ev) => {
        const r = b.getBoundingClientRect();
        const x = (ev.clientX - r.left) / r.width - 0.5;
        const y = (ev.clientY - r.top) / r.height - 0.5;
        b.style.transform = `perspective(700px) rotateX(${(-y * 3).toFixed(2)}deg) rotateY(${(x * 4).toFixed(2)}deg) translateY(-1px)`;
      });
      b.addEventListener("mouseleave", () => { b.style.transform = ""; });
    });
  }
})();

/* ---------- 新手教程：第一次打开手把手带一遍 ----------
 * 6 屏翻页卡片，弹层自己盖在页面上——不进目录栏、不参与栏目路由、不算任何数字。
 * 翻到最后一屏点「开始使用」、点 ✕、或按 Esc 都算看完：记进 localStorage，下次不再自动弹；
 * 「00 开始体检」里的「📖 新手教程」按钮随时重看。
 * 验收：uitest_cdp.py 的 TUT_JS 会真点一遍（必须弹出 → 翻得动 → 关得掉 → 记住已看）。 */
const TUT_KEY = "ds-tut-v1";
const TUT_STEPS = [
  { ico: "👋", title: "先认识我一下", html:
    "<p>我是 <b>cmchen Sonar</b>，你的磁盘管家。只会干三件事：</p>" +
    "<ol><li>告诉你<b>硬盘被什么吃掉了</b>；</li>" +
    "<li>把「能不能删」标成 <b>🟢🟡🔴 三盏灯</b>；</li>" +
    "<li>删除<b>永远先进回收站</b>，手滑了还能捞回来。</li></ol>" +
    "<p>扫描全程<b>只看不动</b>，绝不会弄坏你的文件。</p>" },
  { ico: "🚀", title: "用法就三步", html:
    "<ol><li>点下面的 <b>「快速扫描」</b>（最快）或「全盘扫描」（最全）；</li>" +
    "<li>等进度跑完——想停随时点 <b>「停止扫描」</b>；</li>" +
    "<li>从上往下看报告，照着建议清理。</li></ol>" +
    "<p>全程不用懂电脑，拿不准的地方下面几屏逐个讲。</p>" },
  { ico: "📖", title: "报告从左边目录栏读", html:
    "<p>左边那一条<b>目录栏</b>就像书的目录，点哪项只看哪项，不用把整页滚到底：</p>" +
    "<ol><li><b>01 磁盘总览</b>——三个大数字先看个总，想留档就点「导出」；</li>" +
    "<li><b>02 清理建议</b>——先清什么、能不能删；</li>" +
    "<li><b>03 空间地图</b>——谁最占地方，点方块钻进去；</li>" +
    "<li><b>04 重复文件 / 05 回收站</b>——同一份存了几遍、删掉的东西在哪。</li></ol>" },
  { ico: "🚦", title: "记住三盏灯就够了", html:
    "<p><b>🟢 可自动清理</b>：缓存、临时文件，删了能再生——<b>放心删</b>；</p>" +
    "<p><b>🟡 需人工判断</b>：可能是你要的东西——先点「打开位置」<b>亲眼看一眼</b>再定；</p>" +
    "<p><b>🔴 谨慎清理</b>：软件本体或你的数据——<b>别手动删</b>，按卡片里写的正规途径走。</p>" +
    "<p>拿不准就记：<b>绿色随便点，黄色多看一眼，红色别碰</b>。</p>" },
  { ico: "🗺️", title: "两个最好用的视图", html:
    "<p><b>空间地图</b>：方块越大＝越占地方，颜色＝能不能删；<b>点方块钻进去</b>一层层看。</p>" +
    "<p><b>重复文件</b>：同一份内容存了好几遍时，点 <b>「整组只留一份」</b>一次清完——每组自动留一份，多余的进回收站。</p>" +
    "<p>方块太小放不下名字的，点「看这一层的清单」有完整列表。</p>" },
  { ico: "✅", title: "最后一句叮嘱", html:
    "<p>删完的文件都在<b>回收站</b>里——<b>清空回收站才真正释放空间</b>。</p>" +
    "<p>「01 磁盘总览」的导出里带着这次扫描的<b>用时和速度</b>，想留档就点它。</p>" +
    "<p>以后想再看这套教程：<b>「00 开始体检」→「📖 新手教程」</b>。</p>" },
];
let tutIdx = 0, tutPrevFocus = null;

function tutSeen() { try { return localStorage.getItem(TUT_KEY) === "1"; } catch (e) { return false; } }
function tutRemember() { try { localStorage.setItem(TUT_KEY, "1"); } catch (e) { /* 隐私模式存不了：下次再弹 */ } }

function tutRender() {
  const s = TUT_STEPS[tutIdx] || TUT_STEPS[0];
  const set = (id, v) => { const el = $(id); if (el) el.textContent = v; };
  const body = $("tut-body");
  if (body) body.innerHTML = s.html;
  set("tut-emoji", s.ico);
  set("tut-title", s.title);
  set("tut-step", (tutIdx + 1) + " / " + TUT_STEPS.length);
  const dots = $("tut-dots");
  if (dots) dots.innerHTML = TUT_STEPS.map((_, i) => `<i class="${i <= tutIdx ? "on" : ""}"></i>`).join("");
  const prev = $("tut-prev");
  if (prev) prev.disabled = tutIdx === 0;
  const next = $("tut-next");
  if (next) next.textContent = tutIdx === TUT_STEPS.length - 1 ? "开始使用 🎉" : "下一步";
}

function tutOpen() {
  const ov = $("tut-overlay");
  if (!ov) return;
  tutIdx = 0;
  try { tutPrevFocus = document.activeElement; } catch (e) { tutPrevFocus = null; }
  tutRender();
  ov.classList.remove("hidden");
  const next = $("tut-next");
  if (next && next.focus) next.focus();
}

function tutClose() {
  const ov = $("tut-overlay");
  if (!ov || ov.classList.contains("hidden")) return;
  ov.classList.add("hidden");
  tutRemember();
  if (tutPrevFocus && tutPrevFocus.focus) { try { tutPrevFocus.focus(); } catch (e) { /* 元素可能已不在 */ } }
  tutPrevFocus = null;
}

on("tut-next", "onclick", () => {
  if (tutIdx >= TUT_STEPS.length - 1) { tutClose(); return; }
  tutIdx += 1;
  tutRender();
});
on("tut-prev", "onclick", () => { if (tutIdx > 0) { tutIdx -= 1; tutRender(); } });
on("tut-close", "onclick", tutClose);
on("tut-replay", "onclick", tutOpen);

/* ---------- 系统架构（顶栏按钮 → 全屏说明卡，Esc/✕/点空白都能关） ----------
 * 不是栏目：不进目录栏、不写 hash、不参与单栏切换——它是一篇"随查随走"的说明，
 * 关掉就回到进来之前那一栏（与「文件夹浏览」的按需面板同一套心智）。 */
let archPrevFocus = null;
function archOpen() {
  const ov = $("arch-overlay");
  if (!ov) return;
  try { archPrevFocus = document.activeElement; } catch (e) { archPrevFocus = null; }
  ov.classList.remove("hidden");
  const cl = $("arch-close");
  if (cl && cl.focus) cl.focus();   /* 焦点送进对话框：键盘用户不用摸回页面 */
}
function archClose() {
  const ov = $("arch-overlay");
  if (!ov || ov.classList.contains("hidden")) return false;
  ov.classList.add("hidden");
  if (archPrevFocus && archPrevFocus.focus) { try { archPrevFocus.focus(); } catch (e) { /* 元素可能已不在 */ } }
  archPrevFocus = null;
  return true;
}
on("arch-btn", "onclick", archOpen);
on("arch-close", "onclick", archClose);
on("arch-done", "onclick", archClose);
on("arch-overlay", "onclick", (e) => { if (e && e.target === $("arch-overlay")) archClose(); });   /* 点空白处关，点卡片不关 */

document.addEventListener("keydown", (e) => {
  if (!e || e.key !== "Escape") return;
  if (archClose()) return;   /* 两层叠着时（教程里再点架构）先关最上面这层 */
  tutClose();
});
/* 首次打开直接弹——不走定时器：页面被系统压在后台时 setTimeout 会被节流到分钟级，
 * 教程就会"迟到"到没人等它（应用窗口验收真踩到过一次）。同步打开 = 第一帧就带着教程。 */
if (!tutSeen()) { try { tutOpen(); } catch (e) { /* 教程坏了不能影响主流程 */ } }
