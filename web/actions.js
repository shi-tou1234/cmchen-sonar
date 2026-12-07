/* ============================================================
   cmchen Sonar · web/actions.js —— 删除与批处理（第 5/6 个）
   职责：删除唯一入口 doTrash（提交作业 → 轮询 → 按 code 分流）、deleteRow、
         嵌套扫描 sweepNested、永久删除 doPurge；回收站与重复文件/绿灯批量都走这里。
   红线：批量入口只许走回收站；永久删除只挂在单行按钮上（有判据盯着，见手册第 14 章）。
   ============================================================ */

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
      "需要还原就去系统回收站；点「↻ 重新扫描」刷新上面的数字。", 4200, true);   /* titleHtml：加粗标记，name 已 esc() */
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
      : code === "busy" ? (who ? `没能删除：${whoTxt} 正占着它` : (d.error || "系统拒绝了删除操作"))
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
