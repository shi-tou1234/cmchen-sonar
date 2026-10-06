/* ============================================================
   cmchen Sonar · web/panels.js —— 栏目渲染（第 4/6 个）
   职责：磁盘总览（三种 scope）、回收站卡、空间地图（SVG 与下钻运镜）、文件夹浏览、
         清理建议（三档卡 / 一键清理绿灯 / 建议清单）与重复文件明细卡。
   依赖：human / overviewScope / exportMd / exportCsv（pure.js）、data-* / $ / on（app.js）、
         toast / twoStep（ui.js）、deleteRow / doTrash（actions.js）——均在使用时调用。
   ============================================================ */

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
    const go = () => browse(el.dataset.p);
    el.onclick = go;
    kbClick(el, go);   /* 键盘可达（P1-16） */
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
    const go = (e) => { e.stopPropagation(); browse(tr.dataset.p); };
    tr.querySelector(".pt").onclick = go;
    tr.querySelector(".ic").onclick = go;
    kbClick(tr.querySelector(".pt"), go);   /* 下钻行键盘可达（P1-16） */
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
  $("browser").scrollIntoView({ behavior: REDUCED ? "auto" : "smooth", block: "start" });   /* 减动效时不做平滑滚动（2026-10-05 审查） */
}
on("brow-close", "onclick", () => {
  $("browser").classList.add("hidden");
  /* 关掉清单 → 回到进来之前那一栏（通常是空间地图） */
  const back = prevPanel !== "browser" && panelReady(prevPanel) ? prevPanel
    : (panelReady("treemap") ? "treemap" : "scan-entry");
  showPanel(back);
});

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
    /* 成员渲染窗口化（P1-14，2026-10-05 审查）：默认只建前 MEM_LIMIT 行 DOM——
     * 重复组恰恰最容易是大组（一份全盘备份几千份同一文件），逐个建 DOM+闭包会把
     * 主线程一次冻住。"展开全部"按 200 行为一批、用 rAF 分批补齐，期间界面不卡。 */
    const MEM_LIMIT = 20;
    const addRows = (from, to) => {
      for (let i = from; i < to && i < grp.members.length; i++) {
        const m = grp.members[i];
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
      }
    };
    addRows(0, MEM_LIMIT);
    if (grp.members.length > MEM_LIMIT) {
      const moreBtn = document.createElement("button");
      moreBtn.className = "primary-btn mini";
      moreBtn.textContent = `展开全部 ${grp.members.length} 份`;
      moreBtn.title = "分批补齐剩余成员（不会卡住页面）";
      moreBtn.onclick = () => {
        moreBtn.disabled = true;
        moreBtn.textContent = "展开中…";
        let i = MEM_LIMIT;
        const chunk = () => {
          const end = Math.min(i + 200, grp.members.length);
          addRows(i, end);
          i = end;
          if (i < grp.members.length) requestAnimationFrame(chunk);
          else moreBtn.remove();
        };
        chunk();
      };
      list.appendChild(moreBtn);
    }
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
  /* 「怎么删」不再单独占一行：绿灯就是每行的「移到回收站」按钮、黄红就是
   * 「打开位置」按钮，用户站在按钮前还要读一遍"请点移到回收站"是废话。
   * 它唯一有信息量的部分（该点哪个按钮）挂到「具体位置」标题行的胶囊上。
   * 字段仍从 JSON 取，接口契约与判据不变——只是不再单独渲染一行。 */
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

  /* 「具体位置」标题行右侧挂一个动作胶囊：把原先独立的「怎么删」那行
   * 收在这里。用户读标题的同时就知道这堆行该点什么，不用先读完三段文案。 */
  const title2 = node.querySelector(".sub-title2");
  if (title2) {
    const act2 = document.createElement("span");
    act2.className = "sub-title2-act";
    act2.textContent = tier === "green" ? "点「移到回收站」" : "点「打开位置」";
    title2.appendChild(act2);
  }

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
