/* ============================================================
   cmchen Sonar · web/scan.js —— 扫描与报告管线（第 3/6 个）
   职责：startScan 提交扫描与停止、pollStatus 状态轮询（两幕去重进度 / ETA / 文件流）、
         报告加载 loadReport 与导出下载。
   依赖：api()（app.js）、toast()（ui.js）、renderXxx()（panels.js）——都在点击/轮询时调用，
         所以脚本顺序只要求它们比本文件先加载；本文件自身不产生首帧执行。
   ============================================================ */

async function startScan(mode, root) {
  const skipDup = !$("opt-dedup").checked;
  const body = root ? { mode, root } : { mode };
  body.skipDup = skipDup;
  body.dupCache = $("opt-dupcache").checked;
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
  /* 绑定本轮代号：后面的轮询只认这个代号，上一轮迟到的响应会被直接丢弃。
   * 服务端没给（旧版/异常响应）就留 0，由轮询首拍自认。 */
  {
    const j = jget(t);
    pollGen = (j && j.scan) || 0;
  }
  lastScan = { mode, root };
  lastRecent = "";
  progPrev = null; progSpeed = 0;      /* 新扫描的速度重新起算，别继承上一轮的 */
  $("prog-eta").textContent = "";
  /* 失联残留复位（上一轮可能停在失联的变淡态）：不复位的话，重扫成功进度条仍是灰的 */
  $("prog-fill").style.opacity = "";
  $("prog-pct").parentElement.style.opacity = "";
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
let lastRecent = "";
let progPrev = null, progSpeed = 0;   /* 上一次采样点与平滑后的速率（每轮扫描开始时清空） */

let pollFailCount = 0;   /* 连续失联次数：退避重排的依据（600ms 起、2s 封顶） */
let pollGen = 0;         /* 当前轮询绑定的扫描代号（/api/status 的 scan；0=尚未绑定） */

function pollStatus() {
  if (pollTimer) clearTimeout(pollTimer);
  pollTimer = setTimeout(async () => {
    const myGen = pollGen;   /* 这一拍属于哪一轮：迟到响应拿它和最新代号对账 */
    let st = null;
    try {
      /* 状态查询是轻量的（锁内快照）。给它 8s 硬超时：服务真卡住时宁可走"失联"
       * 退避分支，也不要让一个 pending 的 fetch 把整条轮询链挂死。
       * 响应必须是"有 phase 的对象"才算有效——403 的 error JSON、半截响应、"{}" 都不算。 */
      const [r, t] = await api("/api/status", { timeout: 8000 });
      const j = r.ok ? jget(t) : null;
      st = j && j.phase ? j : null;
    } catch (e) { st = null; }
    if (!st) {
      /* 失联不再断链（P0-3，2026-10-05 审查）：一次网络抖动不该把轮询永久打死、
       * 停止扫描也没人收尾。原地变淡表示失联，按退避重排下一拍——服务恢复即自愈；
       * 恢复后的透明度复位在下面的正常分支里做（这里只管"变淡 + 继续等"）。 */
      pollFailCount++;
      $("prog-text").textContent = "服务暂时没响应——黑窗若被关掉请重新打开 cmchen Sonar；正在自动重试…";
      $("prog-fill").style.opacity = "0.25";
      $("prog-pct").parentElement.style.opacity = ".35";
      pollTimer = setTimeout(pollStatus, Math.min(2000, 600 * pollFailCount));
      return;
    }
    /* 旧轮次的迟到响应：代号对不上就整条丢弃——不碰 UI、不推进度，下一拍再问。
     * 少了这一步，新扫描刚起步时可能被上一轮的 idle/ready 打回旧状态（关掉进度条、
     * 甚至去加载已经作废的报告）。 */
    if (myGen && st.scan && st.scan !== myGen) { pollTimer = setTimeout(pollStatus, 600); return; }
    if (!pollGen && st.scan) pollGen = st.scan;   /* 页面恢复：首拍自认这一轮 */
    pollFailCount = 0;
    /* 从失联里活过来了（含同一次扫描中途失联又恢复）：复位失联分支压下的透明度。
     * startScan 的复位只管"新一轮"，这里管"同一轮"，两处都要有。 */
    $("prog-fill").style.opacity = "";
    $("prog-pct").parentElement.style.opacity = "";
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
    {   /* 读屏口径（P1-10）：不定进度移除 valuenow，确定进度实时更新 */
      const pa = $("prog-aria");
      if (pa) { if (indet) pa.removeAttribute("aria-valuenow"); else pa.setAttribute("aria-valuenow", String(pct)); }
    }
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
    const recent = (st.recent || []).slice(-9);
    const recentKey = JSON.stringify(recent);
    if (recent.length) {
      if (recentKey !== lastRecent) {
        lastRecent = recentKey;
        stream.innerHTML = recent.map((n, i) => {
          const ic = /\.(dll|exe|sys|lnk|url|msi|bat|cmd)$/i.test(n) ? "📄" : "🗂";
          const opacity = (0.25 + 0.75 * (i + 1) / recent.length).toFixed(2);
          return `<div class="fs-line" style="opacity:${opacity}">${ic} ${esc(n)}</div>`;
        }).join("");
      }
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
  /* 两个接口各自兜底：盘列表拿不到不该连累报告本身。disks 缺失时传空数组——
   * overviewScope 会按"查不到盘"退化，而不是对 undefined 调 filter。 */
  const [, dt] = await api("/api/disks", { timeout: 15000 });
  const dj = jget(dt);
  const disks = dj && Array.isArray(dj.disks) ? dj.disks : [];
  const [r, t] = await api("/api/report", { timeout: 30000 });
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
  const rep = jget(t);
  /* 结构闸门：字段不齐（半截响应 / 新旧版本不匹配）就按"取不到"处理并重试。
   * 直接往下走只会在 renderXxx 里抛 TypeError——页面标题变 ERR:，比"报告取不到"更难懂。 */
  if (!rep || !rep.stats || !rep.tiers || !rep.tiers.green || !rep.tiers.yellow ||
      !rep.tiers.red || !Array.isArray(rep.roots) || !rep.dup) {
    if (reportMiss < 2) {
      reportMiss++;
      toast("warn", "报告数据还不完整，正在重试…", "刚扫完时缓存可能还在收尾。", 2600);
      pollStatus();
      return;
    }
    reportMiss = 0;
    toast("bad", "报告数据不完整", "点「↻ 重新扫描」再试一次；如果一直这样，重启程序。", 6000);
    showPanel(panelReady("overview") ? "overview" : "scan-entry");
    return;
  }
  reportMiss = 0;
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
