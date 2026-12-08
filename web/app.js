/* ============================================================
   cmchen Sonar · web/app.js —— 壳（第 1/6 个前端脚本，pure.js 之后加载）
   职责：基础设施（令牌 / api() / 转义 / 版本号 / 错误出口）、主题三态与圆形揭示、
         栏目路由 showPanel、心跳与恢复、全局键盘（Esc 优先关最上层）。
   加载顺序：pure.js → app.js → ui.js → scan.js → panels.js → actions.js。
   五份脚本共享全局作用域：同名的 const/let/function 只能定义一次，改名要全库搜。
   ============================================================ */

/* cmchen Sonar 网页逻辑：只认本机 C 服务给出的 JSON，不造任何数字。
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

/* 所有 API 调用都带上令牌头（Cookie 通道仍在，两条路任一条通就行）。
 * 每个请求都带硬超时（默认 20s；调用点可用 opt.timeout 覆盖）：fetch 不会因为
 * 服务端卡住而自己失败，而服务是单线程的——一个永远不回的请求会把轮询永久钉在原地，
 * 页面从此停在"准备中…"。超时走 AbortController，落到下面的 catch 统一收口。 */
const API_TIMEOUT_MS = 20000;
const api = (p, opt) => {
  const o = opt ? Object.assign({}, opt) : {};
  const ms = o.timeout || API_TIMEOUT_MS;
  delete o.timeout;
  o.headers = Object.assign({ "X-Ds-Client": "1" }, o.headers || {}, TOKEN ? { "X-Ds-Token": TOKEN } : {});
  let timer = 0, ctl = null;
  if (typeof AbortController === "function" && !o.signal) {
    ctl = new AbortController();
    o.signal = ctl.signal;
    timer = setTimeout(() => { try { ctl.abort(); } catch (e) { /* 已结束 */ } }, ms);
  }
  /* 网络错误就地兜底：fetch 的 TypeError 没人接住会顶到 window.onunhandledrejection，
   * 把窗口标题改成 ERR:（CI 真点验收实测撞过：高负载 runner 上一个轮询被重置，
   * 删除全部成功却因为标题带 ERR 被判失败）。超时（AbortError）走同一条路。
   * 转成 ok:0 + "{}"，各调用点走自己的"服务没响应"分支；轮询类调用下一拍自然重试。 */
  return fetch(p, o)
    .then(async (r) => [r, await r.text()])
    .catch(() => [{ ok: false, status: 0 }, "{}"])
    .then((res) => { if (timer) clearTimeout(timer); return res; });
};

/* JSON 的安全出口：api() 失败时给的是 "{}"，半截响应也可能根本不是 JSON。
 * 调用方拿 null 走"数据不可用"分支，别让 JSON.parse 的异常冒到标题上。 */
function jget(s) {
  try {
    const v = JSON.parse(s);
    return v && typeof v === "object" ? v : null;
  } catch (e) { return null; }
}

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
const UI_VERSION = "2.5.0";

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
/* View Transition 在"文档不可见"等状态下会被浏览器中止——那是良性中止（下面两处调用
   也加了 !document.hidden 的快路兜底），不能把标题打成 ERR:：应用窗口真点验收曾被它误判。 */
const VT_BENIGN = /Transition was aborted|Transition was skipped/i;
window.onerror = (m) => { if (!VT_BENIGN.test(String(m))) document.title = "ERR:" + m; };
window.addEventListener("unhandledrejection", (e) => {
  const vm = (e.reason && e.reason.message) || e.reason;
  if (!VT_BENIGN.test(String(vm))) document.title = "ERR:" + vm;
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

  if (motionOK && document.startViewTransition && !document.hidden) {
    themeRevealStyle.textContent = revealKeyframes(document.getElementById("theme-btn"));
    html.classList.add("ds-vt");
    themeSwitching = true;
    vtBusy = true;
    try {
      const vt = document.startViewTransition(() => setTheme(nextTheme));
      if (vt.updateCallbackDone) vt.updateCallbackDone.catch(() => {});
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
  if (HAS_VT && from !== to && !vtBusy && !document.hidden) {
    /* 往下走就从下方进、往上走从上方进——方向感让"换栏"这件事看得明白。
     * 只让内容区这一块动（fade-slot），目录栏钉住不动（side-slot 关动画）；
     * 不再做"目录项编号长成眉标"的共享元素飞行——那一小块数字横穿画面反而分神。 */
    const dir = PANEL_ORDER.indexOf(to) >= PANEL_ORDER.indexOf(from) ? 1 : -1;
    document.documentElement.style.setProperty("--vt-shift", (dir * 14) + "px");
    document.documentElement.classList.add("ds-vt-panel");
    vtBusy = true;
    try {
      const vt = document.startViewTransition(swap);
      if (vt.updateCallbackDone) vt.updateCallbackDone.catch(() => {});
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

document.addEventListener("keydown", (e) => {
  if (!e || e.key !== "Escape") return;
  if (archClose()) return;   /* 两层叠着时（教程里再点架构）先关最上面这层 */
  tutClose();
});
