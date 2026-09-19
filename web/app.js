/* DiskSight 网页逻辑：只认本机 C 服务给出的 JSON，不造任何数字。 */
"use strict";

const $ = (id) => document.getElementById(id);
const api = (p, opt) => fetch(p, opt).then(async (r) => [r, await r.text()]);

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

/* 明暗切换：默认跟随系统，点一下强制切换并记住 */
$("theme-btn").onclick = () => {
  const dark = document.body.classList.toggle("dark-mode");
  document.body.classList.toggle("light-mode", !dark);
  localStorage.setItem("ds-theme", dark ? "dark" : "light");
};
(() => {
  const t = localStorage.getItem("ds-theme");
  if (t === "dark") document.body.classList.add("dark-mode");
  if (t === "light") document.body.classList.add("light-mode");
})();

let lastScan = null;   /* {mode, root} 供重扫 */
let pollTimer = null;

/* ---------- 三种扫描入口 ---------- */
document.querySelectorAll(".mode-btn").forEach((b) => {
  b.onclick = () => startScan(b.dataset.mode, null);
});
$("mode-custom").onclick = () => {
  $("custom-box").classList.toggle("hidden");
  $("custom-root").focus();
};
$("custom-go").onclick = () => {
  const p = $("custom-root").value.trim();
  if (!p) { alert("先填一个文件夹路径"); return; }
  startScan("custom", p);
};

async function startScan(mode, root) {
  if (mode === "full" && !confirm("全盘扫描会遍历所有固定硬盘，可能要几分钟，继续吗？")) return;
  const body = root ? { mode, root } : { mode };
  const [r, t] = await api("/api/scan", {
    method: "POST",
    headers: { "Content-Type": "application/json" },
    body: JSON.stringify(body),
  });
  if (r.status === 409) { alert("已经有一个扫描在跑了，稍等它完成。"); return; }
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "启动失败"; } })();
    if (mode === "custom" && !root) { /* 从模式按钮点进来 → 展开输入框 */ $("custom-box").classList.remove("hidden"); return; }
    alert("扫描启动失败：" + msg);
    return;
  }
  lastScan = { mode, root };
  ["overview", "toplists", "advice", "tiers", "longterm"].forEach((id) => $(id).classList.add("hidden"));
  $("progress-card").classList.remove("hidden");
  pollStatus();
}

function pollStatus() {
  if (pollTimer) clearTimeout(pollTimer);
  pollTimer = setTimeout(async () => {
    const [r, t] = await api("/api/status");
    const st = JSON.parse(t);
    $("prog-text").textContent =
      (st.phase === "dedup" ? "正在找重复文件…（要读文件内容，这一步最慢，别关）" +
         (st.roots_total > 1 ? `（第 ${st.roots_done + 1}/${st.roots_total} 块盘）` : "") :
       st.phase === "scanning" ?
         `已看 ${st.files.toLocaleString()} 个文件，合计 ${human(st.bytes)}` +
         (st.roots_total > 1 ? `（第 ${st.roots_done + 1}/${st.roots_total} 块盘）` : "") +
         (st.cur ? `\n正在看：${st.cur}` : "") :
       st.phase === "error" ? "扫描出错：" + st.error : "准备中…");
    $("prog-fill").style.width =
      st.roots_total > 0 ? Math.round(((st.roots_done + (st.phase === "dedup" ? 1 : 0)) / st.roots_total) * 100) + "%" : "8%";
    if (st.phase === "ready") { $("progress-card").classList.add("hidden"); loadReport(); return; }
    if (st.phase === "error") {
      $("prog-text").textContent = "扫描出错：" + st.error + "（可以换个范围再试）";
      return;
    }
    pollStatus();
  }, 600);
}

/* ---------- 报告渲染：总览 → Top → 建议 → 三灯 → 长期 ---------- */
async function loadReport() {
  const [r, t] = await api("/api/report");
  if (!r.ok) { pollStatus(); return; }
  const rep = JSON.parse(t);
  renderOverview(rep);
  renderTop(rep);
  renderAdvice(rep);
  renderTiers(rep);
  ["overview", "toplists", "advice", "tiers", "longterm"].forEach((id) => $(id).classList.remove("hidden"));
}

function renderOverview(rep) {
  const g = rep.tiers.green.total, y = rep.tiers.yellow.total, rr = rep.tiers.red.total;
  const other = rep.tiers.other || 0;
  const total = rep.stats.total_size;
  const seg = (v) => `<span class="${v.cls}" style="width:${(v.v / (total || 1) * 100).toFixed(2)}%"></span>`;
  let html = "";
  rep.roots.forEach((root) => {
    html += `<div class="disk-line"><span>📦 ${esc(root)}</span><span>扫描到 ${human(total)}</span></div>`;
  });
  html += `<div class="seg-bar">` +
    seg({ v: g, cls: "seg-g" }) + seg({ v: y, cls: "seg-y" }) + seg({ v: rr, cls: "seg-r" }) +
    seg({ v: other, cls: "seg-b" }) + `</div>`;
  html += `<div class="pills">
    <span class="pill g">🟢 可自动清 约 ${human(g)}</span>
    <span class="pill y">🟡 需人工判 约 ${human(y)}</span>
    <span class="pill r">🔴 别手动删 约 ${human(rr)}</span>
    <span class="pill b">系统及其他 约 ${human(other)}</span>
  </div>`;
  html += `<p class="muted" style="font-size:13px;margin:8px 0 0">
    文件 ${rep.stats.files.toLocaleString()} 个 / 文件夹 ${rep.stats.dirs.toLocaleString()} 个` +
    (rep.stats.denied ? ` · ${rep.stats.denied} 处无权限跳过` : "") +
    (rep.stats.truncated ? ` · ${rep.stats.truncated} 个目录为快捷方式/联接已停步` : "") +
    (rep.stats.excluded ? ` · ${rep.stats.excluded} 个系统目录按规则跳过` : "") + `</p>`;
  $("overview-body").innerHTML = html;

  const tm = $("treemap");
  tm.innerHTML = "";
  (rep.treemap.items || []).forEach((it) => {
    const d = document.createElement("div");
    d.className = "tm-item";
    d.style.left = it.x / 10 + "%";
    d.style.top = it.y / 6 + "%";
    d.style.width = it.w / 10 + "%";
    d.style.height = it.h / 6 + "%";
    d.style.background = `hsl(${28 + ((it.size % 7) * 9)}, 45%, ${28 + ((it.size % 5) * 7)}%)`;
    d.textContent = `${it.name} ${human(it.size)}`;
    d.title = `${it.path} — ${human(it.size)}`;
    tm.appendChild(d);
  });
}

function renderTop(rep) {
  const fill = (ol, list) => {
    ol.innerHTML = "";
    list.forEach((it) => {
      const li = document.createElement("li");
      li.innerHTML = `<span class="s">${human(it.size)}</span> <span class="p" title="${esc(it.path)}">${esc(it.path)}</span>`;
      ol.appendChild(li);
    });
  };
  fill($("top-files"), rep.top_files);
  fill($("top-dirs"), rep.top_dirs);
}
document.querySelectorAll(".tab-btn").forEach((b) => {
  b.onclick = () => {
    document.querySelectorAll(".tab-btn").forEach((x) => x.classList.remove("active"));
    b.classList.add("active");
    $("top-files").classList.toggle("hidden", b.dataset.tab !== "files");
    $("top-dirs").classList.toggle("hidden", b.dataset.tab !== "dirs");
  };
});

function renderAdvice(rep) {
  const g = rep.tiers.green, y = rep.tiers.yellow, rr = rep.tiers.red;
  const parts = [];
  parts.push(`这次在 <b>${rep.roots.map(esc).join("、")}</b> 一共看到 <b>${human(rep.stats.total_size)}</b>。`);
  if (g.total > 0) parts.push(`最划算的第一步：清理 🟢 <b>${g.items.length} 项可自动清理</b>（约 ${human(g.total)}），删了也不心疼。`);
  if (y.total > 0) parts.push(`🟡 还有 <b>${y.items.length} 项</b>（约 ${human(y.total)}）需要你自己看一眼再定。`);
  if (rr.total > 0) parts.push(`🔴 <b>${rr.items.length} 项</b>（约 ${human(rr.total)}）是软件本体或数据，<b>别手动删</b>。`);
  if (rep.dup_waste > 0) parts.push(`另外发现 <b>${rep.dup.groups} 组重复文件</b>，同一份内容存了好几遍，最多能再省约 <b>${human(rep.dup_waste)}</b>。`);
  $("advice-text").innerHTML = parts.join(" ");
  const note = $("denied-note");
  if (rep.stats.denied || rep.stats.truncated || rep.stats.excluded) {
    note.classList.remove("hidden");
    note.textContent = "小字：有些地方权限不够或属于系统联接，已自动跳过，不影响上面的结论。";
  } else note.classList.add("hidden");
}

function tierCard(tier, item) {
  const tpl = $("tpl-tier-item");
  const node = tpl.content.cloneNode(true);
  const q = (f) => node.querySelector(`[data-field="${f}"]`);
  q("label").textContent = item.label;
  q("places").textContent = item.places > 1 ? `${item.places} 处` : "1 处";
  q("size").textContent = `${human(item.size)} · ${item.files} 个文件`;
  q("what").textContent = item.what;
  q("can_delete").textContent = item.can_delete;
  q("consequence").textContent = item.consequence;
  q("how").textContent = item.how;
  const box = node.querySelector(".tier-item");
  box.classList.add("tier-" + tier);

  /* 子项：该类别下最大的具体目录，一处一行，一行一个动作 */
  const list = q("sublist");
  (item.top || []).forEach((sub) => {
    const row = document.createElement("div");
    row.className = "sub-row";
    const info = document.createElement("span");
    info.className = "sub-info";
    info.innerHTML = `<span class="sub-size">${human(sub.size)}</span>` +
      ` <span class="p" title="${esc(sub.path)}">${esc(sub.path)}</span>`;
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
      trashBtn.onclick = async () => {
        if (!confirm(`把这个文件夹移到回收站？\n${sub.path}\n\n后悔了可以去回收站还原。`)) return;
        const [r, t] = await api("/api/trash", {
          method: "POST", headers: { "Content-Type": "application/json" },
          body: JSON.stringify({ path: sub.path }),
        });
        if (r.ok) {
          row.classList.add("done");
          trashBtn.classList.add("hidden");
          const ok = document.createElement("span");
          ok.className = "act-done";
          ok.textContent = "已进回收站 ✓";
          act.appendChild(ok);
        } else {
          const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "失败"; } })();
          alert("没能移到回收站：" + msg);
        }
      };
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
  return node;
}

function renderTiers(rep) {
  const heads = {
    green: "🟢 可自动清理（点开看详情，可直接移到回收站）",
    yellow: "🟡 需人工判断（先「打开位置」看一眼）",
    red: "🔴 谨慎清理（别手删，看正规途径）",
  };
  ["green", "yellow", "red"].forEach((tier) => {
    const box = $("tier-" + tier);
    box.innerHTML = `<div class="tier-head">${heads[tier]}</div>`;
    const items = rep.tiers[tier].items || [];
    if (!items.length) {
      box.innerHTML += `<p class="muted" style="font-size:13px">这次扫描里没有这类内容。</p>`;
      return;
    }
    items.forEach((it) => box.appendChild(tierCard(tier, it)));
  });
}

/* 页面加载时恢复现场：服务端已有完成的扫描就直接出报告，正在扫就接上进度 */
(async () => {
  try {
    const [, t] = await api("/api/status");
    const st = JSON.parse(t);
    if (st.phase === "ready") { loadReport(); return; }
    if (st.phase === "scanning" || st.phase === "dedup") {
      $("progress-card").classList.remove("hidden");
      pollStatus();
    }
  } catch (e) { /* 服务没起来就停在入口页 */ }
})();
