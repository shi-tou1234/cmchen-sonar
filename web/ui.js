/* ============================================================
   cmchen Sonar · web/ui.js —— 通用界面（第 2/6 个）
   职责：扫描入口的页内确认条、右下角操作回执（toast）与"拉栓"二次确认、
         滚动逐卡进场编排、新手教程（6 屏）、系统架构弹层。
   依赖：$ / on / api 来自 app.js；渲染各栏目时投递到 scan.js 与 panels.js。
   ============================================================ */

/* 页脚印上界面版本：出问题时看一眼就知道是不是旧页面 */
(() => {
  const el = document.getElementById("build-id");
  if (el) el.textContent = "界面 v" + UI_VERSION + "（界面资源已内嵌）";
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

/* 让"看着能点"的 span/td 键盘可达（P1-16，2026-10-05 审查）：tabindex + role=button +
 * Enter/Space 触发。鼠标能点的，Tab 也要能到——用在面包屑与下钻行这类伪按钮上。 */
function kbClick(el, fn) {
  el.tabIndex = 0;
  el.setAttribute("role", "button");
  el.addEventListener("keydown", (e) => {
    if (e.key === "Enter" || e.key === " ") { e.preventDefault(); fn(e); }
  });
  return el;
}

/* ---------- 操作回执：右下角弹条，成功那条带"描出来"的对勾 ---------- */
const TICK_SVG = `<svg viewBox="0 0 24 24" aria-hidden="true"><path d="M4.5 12.6l5 5 10-10.4"/></svg>`;
function toast(kind, title, sub, life, titleHtml) {
  const box = $("toasts");
  if (!box) return null;
  /* title 一律过 esc()：它是注入汇点——服务端文案会回显用户可命名的路径（P0-4）。
   * 确要排版标记的调用方走 titleHtml 显式开口（仅 actions.js 成功回执一处），
   * 标记里的动态内容由调用方自行 esc()。 */
  const titleOut = titleHtml ? title : esc(title);
  const el = document.createElement("div");
  el.className = "toast " + kind;
  el.style.setProperty("--life", (life || 3600) + "ms");
  const mark = kind === "ok" ? TICK_SVG : kind === "warn" ? "!" : "✕";
  el.innerHTML = `<span class="tmark">${mark}</span><span class="tx">${titleOut}${sub ? `<small>${esc(sub)}</small>` : ""}</span>`;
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
    "<li>删除<b>默认移入回收站</b>。只有绿灯项可以选择永久删除，确认前请核对路径。</li></ol>" +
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

/* ---------- 模态焦点陷阱（P1-18，2026-10-05 审查） ----------
 * 两个全屏浮层都声明了 aria-modal="true"，但此前 Tab 会穿透到背后的页面——
 * 键盘/读屏用户会跑到"看不见的按钮"上迷路。这里用一个文档级 Tab 处理器把焦点圈在
 * 最上层可见浮层里（循环首尾）；可聚焦元素每次实时查询（浮层内容会变），
 * Esc 关闭与焦点归还沿用各处已有的逻辑（tutClose/archClose 里的 tutPrevFocus/archPrevFocus）。 */
const TRAP_ORDER = ["tut-overlay", "arch-overlay"];   /* DOM 序即层叠序：后者在上 */
function topVisibleOverlay() {
  let top = null;
  for (const id of TRAP_ORDER) {
    const ov = $(id);
    if (ov && !ov.classList.contains("hidden")) top = ov;
  }
  return top;
}
document.addEventListener("keydown", (e) => {
  if (e.key !== "Tab") return;
  const ov = topVisibleOverlay();
  if (!ov) return;
  const list = [...ov.querySelectorAll(
    'button, [href], input, select, textarea, [tabindex]:not([tabindex="-1"])'
  )].filter((n) => !n.disabled && n.getClientRects().length > 0);
  if (!list.length) return;
  const first = list[0], last = list[list.length - 1];
  const active = document.activeElement;
  if (e.shiftKey) {
    if (active === first || !ov.contains(active)) { e.preventDefault(); last.focus(); }
  } else if (active === last || !ov.contains(active)) { e.preventDefault(); first.focus(); }
});

/* 首次打开直接弹——不走定时器：页面被系统压在后台时 setTimeout 会被节流到分钟级，
 * 教程就会"迟到"到没人等它（应用窗口验收真踩到过一次）。同步打开 = 第一帧就带着教程。 */
if (!tutSeen()) { try { tutOpen(); } catch (e) { /* 教程坏了不能影响主流程 */ } }
