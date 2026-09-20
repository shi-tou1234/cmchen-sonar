/* DiskSight 网页逻辑：只认本机 C 服务给出的 JSON，不造任何数字。
   版式学 storage-analyzer：总览纯数据 → 排行表 → 编号建议 → 三灯一行卡 → 长期。 */
"use strict";

const $ = (id) => document.getElementById(id);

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
  return fetch(p, o).then(async (r) => [r, await r.text()]);
};

function human(n) {
  if (!isFinite(n) || n <= 0) return "0 B";
  const u = ["B", "KB", "MB", "GB", "TB"];
  let i = 0;
  while (n >= 1024 && i < u.length - 1) { n /= 1024; i++; }
  return (i === 0 ? n : n.toFixed(n >= 100 ? 0 : 1)) + " " + u[i];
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
const UI_VERSION = "1.4.0";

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
const themeRevealStyle = document.createElement("style");
document.head.appendChild(themeRevealStyle);
let themeAnimTimer = 0;

function applyTheme(dark) {
  document.body.classList.toggle("dark-mode", dark);
  document.body.classList.toggle("light-mode", !dark);
  localStorage.setItem("ds-theme", dark ? "dark" : "light");
}

$("theme-btn").onclick = (ev) => {
  const nextDark = !document.body.classList.contains("dark-mode");
  const motionOK = !window.matchMedia("(prefers-reduced-motion: reduce)").matches;
  if (document.startViewTransition && motionOK) {
    const rect = ev.currentTarget.getBoundingClientRect();
    const x = rect.left + rect.width / 2;
    const y = rect.top + rect.height / 2;
    const radius = Math.hypot(Math.max(x, innerWidth - x), Math.max(y, innerHeight - y)) + 20;
    /* circle() 的百分比半径相对 hypot(宽,高)/√2 解析；用百分比避免高 DPR 下半径缩水 */
    const ref = Math.hypot(innerWidth, innerHeight) / Math.SQRT2;
    const rp = (radius / ref) * 100;
    const xp = ((x / innerWidth) * 100).toFixed(4);
    const yp = ((y / innerHeight) * 100).toFixed(4);
    themeRevealStyle.textContent =
      `@keyframes ds-reveal { from { clip-path: circle(0% at ${xp}% ${yp}%); } ` +
      `to { clip-path: circle(${rp.toFixed(4)}% at ${xp}% ${yp}%); } }`;
    document.documentElement.classList.add("ds-vt");
    const vt = document.startViewTransition(() => applyTheme(nextDark));
    vt.finished.catch(() => {}).finally(() => document.documentElement.classList.remove("ds-vt"));
    return;
  }
  applyTheme(nextDark);
  if (motionOK) {
    const root = document.documentElement;
    root.classList.remove("ds-anim");
    void root.offsetWidth;
    root.classList.add("ds-anim");
    window.clearTimeout(themeAnimTimer);
    themeAnimTimer = window.setTimeout(() => root.classList.remove("ds-anim"), 400);
  }
};
(() => {
  const t = localStorage.getItem("ds-theme");
  if (t === "dark") document.body.classList.add("dark-mode");
  if (t === "light") document.body.classList.add("light-mode");
})();

/* 页脚印上界面版本：出问题时看一眼就知道是不是旧页面 */
(() => {
  const el = document.getElementById("build-id");
  if (el) el.textContent = "界面 v" + UI_VERSION + "（内嵌在程序里，无外部依赖）";
})();

let lastScan = null;   /* {mode, root} 供重扫 */
let pollTimer = null;

/* ---------- 扫描入口：一行轻按钮 ---------- */
document.querySelectorAll(".mode-btn").forEach((b) => {
  if (b.id === "mode-custom") return; /* 自定义有自己的展开逻辑 */
  b.onclick = () => startScan(b.dataset.mode, null);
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

async function startScan(mode, root) {
  if (mode === "full" && !confirm("全盘扫描会遍历所有固定硬盘，可能要几分钟，继续吗？")) return;
  const skipDup = !$("opt-dedup").checked;
  const body = root ? { mode, root } : { mode };
  body.skipDup = skipDup;
  const [r, t] = await api("/api/scan", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  if (r.status === 409) { alert("已经有一个扫描在跑了，稍等它完成。"); return; }
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "启动失败"; } })();
    if (mode === "custom" && !root) { /* 从按钮点进来 → 展开输入框 */ $("custom-box").classList.remove("hidden"); return; }
    alert("扫描启动失败：" + msg);
    return;
  }
  lastScan = { mode, root };
  $("rescan").classList.remove("hidden");
  ["overview", "tiers", "advice", "toplists", "dups", "recycle", "longterm"].forEach((id) => $(id).classList.add("hidden"));
  $("progress-card").classList.remove("hidden");
  pollStatus();
}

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
    $("prog-text").textContent =
      (st.phase === "measuring" ? `正在预估扫描范围的大小…已量到 ${human(st.bytes)}` :
       st.phase === "dedup" ? "正在找重复文件…（要读文件内容，这一步最慢，别关）" +
         (st.roots_total > 1 ? `（第 ${st.roots_done + 1}/${st.roots_total} 块盘）` : "") :
       st.phase === "scanning" ?
         `已看 ${st.files.toLocaleString()} 个文件，合计 ${human(st.bytes)}` +
         (st.roots_total > 1 ? `（第 ${st.roots_done + 1}/${st.roots_total} 块盘）` : "") :
       st.phase === "error" ? "扫描出错：" + st.error : "准备中…");
    /* 百分比口径：扫描中=已完成盘数+当前盘按半程计（封顶 99，避免"没完却 100%"）；
     * 找重复/完成=100。旧公式在去重阶段 +1 会单盘冲到 200%。 */
    /* 百分比口径：分母=预测量得到的范围总大小（bytes_total），分子=已扫字节。
     * 预测量阶段/无分母时退化为按盘计数；找重复与完成=100。 */
    const pct = st.phase === "measuring" ? 0
      : st.phase === "dedup" ? 100
      : st.bytes_total > 0 && st.phase === "scanning" ? Math.min(99, Math.round(st.bytes / st.bytes_total * 100))
      : st.roots_total > 0 ? Math.min(99, Math.round(st.roots_done / st.roots_total * 100))
      : 8;
    $("prog-fill").style.width = Math.min(100, pct) + "%";
    $("prog-pct").textContent = pct;                       /* 舞台大百分比 */
    $("prog-files").textContent = (st.files || 0).toLocaleString();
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
    if (st.phase === "ready") { $("progress-card").classList.add("hidden"); loadReport(); return; }
    if (st.phase === "error") {
      $("prog-text").textContent = "扫描出错：" + st.error + "（可以换个范围再试）";
      return;
    }
    pollStatus();
  }, 600);
}

/* ---------- 报告渲染 ---------- */
async function loadReport() {
  const [, dt] = await api("/api/disks");
  const disks = JSON.parse(dt).disks;
  const [r, t] = await api("/api/report");
  if (!r.ok) { pollStatus(); return; }
  const rep = JSON.parse(t);
  renderOverview(rep, disks);
  renderRecycle(rep);
  renderTop(rep);
  renderDup(rep);
  renderAdvice(rep);
  renderTiers(rep);
  /* 阅读流顺序：总览 → 清理建议 → 执行建议 → 占用排行 → (下钻) → 重复文件 → 回收站 → 长期 */
  ["overview", "tiers", "advice", "toplists", "dups", "recycle", "longterm"].forEach((id) => $(id).classList.remove("hidden"));
  $("dups").classList.toggle("hidden", !!rep.skip_dup);   /* 用户选了不找重复 → 本卡不出现 */
  /* 报告揭晓：三个大数字滚动 + 轻微一跳，仪式感 */
  document.querySelectorAll("#overview .stat .num").forEach((el) => {
    countup(el, +el.dataset.v || 0);
    el.closest(".stat").classList.add("bump");
  });
  if (lastScan) $("rescan").classList.remove("hidden");
}

function driveOf(root) {
  const m = String(root).match(/^([A-Za-z]):/);
  return m ? m[1].toUpperCase() + ":" : "";
}

function renderOverview(rep, disks) {
  const g = rep.tiers.green.total, y = rep.tiers.yellow.total, rr = rep.tiers.red.total;
  const other = rep.tiers.other || 0;
  const total = rep.stats.total_size || 1;
  const rootDrive = driveOf(rep.roots[0]);
  const disk = disks.find((d) => (d.letter || "").toUpperCase().startsWith(rootDrive)) ||
               disks.find((d) => d.type === "fixed") || { total: 0, used: 0, free: 0 };
  const seg = (v) => `<span class="${v.cls}" style="width:${(v.v / total * 100).toFixed(2)}%"></span>`;

  let html = `<div class="stat-row">
    <div class="stat"><div class="lab">${esc(rootDrive)} 总容量</div><div class="num" data-v="${disk.total}">–</div></div>
    <div class="stat"><div class="lab">已用</div><div class="num" data-v="${disk.used}">–</div></div>
    <div class="stat"><div class="lab">可用</div><div class="num" data-v="${disk.free}">–</div></div>
  </div>
  <div class="muted" style="font-size:12px;margin-bottom:6px">本次扫描 ${esc(rep.roots.join("、"))}，扫到 ${human(rep.stats.total_size)}，构成按清理难易分段着色：</div>
  <div class="seg-bar">` +
    seg({ v: g, cls: "seg-g" }) + seg({ v: y, cls: "seg-y" }) + seg({ v: rr, cls: "seg-r" }) +
    seg({ v: other, cls: "seg-b" }) + `</div>
  <div class="pills">
    <span class="pill g">🟢 可自动清 约 ${human(g)}</span>
    <span class="pill y">🟡 需手动判 约 ${human(y)}</span>
    <span class="pill r">🔴 谨慎清理 约 ${human(rr)}</span>
    <span class="pill b">系统及其他 约 ${human(other)}</span>
  </div>`;
  $("overview-body").innerHTML = html;

  /* 折叠区：其他盘 / 文件统计 / 空间地图 */
  let extra = "";
  const others = disks.filter((d) => d.type === "fixed" && d.total > 0 &&
    !(d.letter || "").toUpperCase().startsWith(rootDrive));
  if (others.length) {
    extra += `<div class="sub-title2">其他盘</div>`;
    others.forEach((d) => {
      const pct = (d.used / d.total * 100).toFixed(1);
      extra += `<div class="other-disk"><span class="od-letter">${esc(d.letter)}</span>` +
        `<span class="od-bar"><span class="od-fill" style="width:${pct}%"></span></span>` +
        `<span class="od-num">${human(d.used)} / ${human(d.total)}</span></div>`;
    });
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
  if (seen.bytes > 0) parts.push(`本次扫描范围内看到回收站内容约 <b>${human(seen.bytes)}</b>（${seen.files} 个文件）。`);
  body.innerHTML = `<p style="margin:2px 0 8px">${parts.join(" ")}</p>`;
  const btn = document.createElement("button");
  btn.className = "ghost-btn";
  btn.textContent = "🗑 打开系统回收站";
  btn.onclick = async () => {
    const [r] = await api("/api/recycle/open", { method: "POST" });
    if (!r.ok) alert("没能打开回收站窗口");
  };
  body.appendChild(btn);
}

function renderTop(rep) {
  document.querySelector('[data-field="topcount"]').textContent =
    `大文件夹 · 共 ${rep.top_dirs.length} 个`;
  const SYS = /^(pagefile|hiberfil|swapfile)\.sys$/i;
  let html = `<table class="top-table">`;
  rep.top_dirs.slice(0, 10).forEach((it, i) => {
    const name = it.path.split("/").pop() || it.path;
    const tag = SYS.test(name) ? ` <span class="sys-tag">系统文件，别动</span>` : "";
    html += `<tr class="rowlink" data-path="${esc(it.path)}"><td class="rk">${i + 1}</td><td class="sz">${human(it.size)}</td>` +
      `<td class="pt" title="${esc(it.path)}">${esc(it.path)}${tag}</td></tr>`;
  });
  html += `</table>`;
  $("top-body").innerHTML = html;
  $("top-body").querySelectorAll("tr.rowlink").forEach((tr) => {
    tr.onclick = () => browse(tr.dataset.path);
  });
}

/* ---------- 文件夹浏览（下钻） ---------- */
async function browse(path) {
  const [r, t] = await api("/api/list?path=" + encodeURIComponent(path));
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "打不开"; } })();
    alert("钻不进去：" + msg);
    return;
  }
  const data = JSON.parse(t);
  $("browser").classList.remove("hidden");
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
$("brow-close").onclick = () => $("browser").classList.add("hidden");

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
  if (d.code === "running") return { ok: false, code: "running" };
  if (r.ok) {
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
    const bad = code === "busy" || code === "norecycle";
    const title = code === "partial" ? "只删掉了一部分"
      : code === "busy" ? "没能删除：它正被占用"
      : code === "norecycle" ? "这块盘上的回收站用不了"
      : code === "toolong" ? "路径太长，系统接口删不动"
      : code === "noready" ? "先扫一次再删"
      : code === "outside" ? "这个路径不在本次扫描范围内"
      : "没能移到回收站";
    toast(bad ? "bad" : "warn", title, `${d.error || "未知原因"}（${name}）`, 5600);
  }
  return { ok: !!r.ok, code, status: r.status, msg: d.error || "" };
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
  rowNote(row, res.code === "norecycle" || res.code === "toolong" ? "warn" : "bad",
          res.msg || "没能删除。");
  if (row.querySelector(".row-tools")) return;
  const tools = document.createElement("div");
  tools.className = "row-tools";
  const openBtn = document.createElement("button");
  openBtn.className = "ghost-btn mini";
  openBtn.textContent = "打开位置看一眼";
  openBtn.onclick = (e) => { e.stopPropagation(); api("/api/open?path=" + encodeURIComponent(path)); };
  tools.appendChild(openBtn);
  row.appendChild(tools);
  if (res.code === "busy" || res.code === "partial") offerIdle(row);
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
  if (!rep.dup.groups) {
    body.innerHTML = `<p class="muted" style="font-size:13px;margin:4px 0">这次扫描没发现重复文件。</p>`;
    return;
  }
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
 * → 自动清理本次运行并退出（黑色小窗自己关掉；本程序运行全程零临时文件，退出即净） */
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
      pollStatus();
    }
  } catch (e) { document.title = "ERR:" + (e && e.message ? e.message : e); /* 临时调试 */ }
})();

/* 重新扫描：用与上次相同的模式/范围再跑一遍（删完东西刷新数字用） */
$("rescan").onclick = () => {
  if (!lastScan) { $("rescan").classList.add("hidden"); return; }
  startScan(lastScan.mode, lastScan.root);
};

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
