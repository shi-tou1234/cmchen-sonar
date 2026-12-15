/* cmchen Sonar · 前端纯函数层（浏览器 + Node 双模，零依赖）
 *
 * 借鉴 D:\项目\串口\js\pure.js 的做法：把"同样输入永远给同样输出"的东西单独放一层，
 * 这样它们能被 Node 直接测，不用起浏览器。
 *
 * 这里的纯函数属于"算错了不会报错、只会让页面说假话"那一类（格式化、速率与剩余时间、
 * 扫描结语、导出 Markdown/CSV），所以它们必须能被已知用例钉住。
 * 浏览器里挂到 window（app.js 的调用一行都不用改），Node 里走 module.exports。
 */
(function (root) {
  "use strict";

  function human(n) {
    if (!isFinite(n) || n <= 0) return "0 B";
    const u = ["B", "KiB", "MiB", "GiB", "TiB"];
    let i = 0;
    while (n >= 1024 && i < u.length - 1) { n /= 1024; i++; }
    return (i === 0 ? n : n.toFixed(n >= 100 ? 0 : 1)) + " " + u[i];
  }

  /* 速度与剩余时间：两个纯函数（好单测、好反验）。
   * 采样不足、字节倒退、总大小未知一律返回"没有"，绝不给用户编一个假数字。 */
  function speedSample(prevBytes, prevMs, bytes, ms) {
    if (prevBytes == null || prevMs == null) return -1;
    const dt = (ms - prevMs) / 1000;
    if (!(dt > 0.05)) return -1;
    const db = bytes - prevBytes;
    if (db < 0) return -1;
    return db / dt;
  }

  function etaText(bytes, total, speedBps) {
    if (!(total > 0) || bytes >= total || !(speedBps > 0)) return "";
    const left = (total - bytes) / speedBps;
    const t = left < 1 ? "不到 1 秒" : left < 60 ? Math.round(left) + " 秒" : Math.round(left / 60) + " 分钟";
    return `约 ${speedLine(speedBps)} · 还剩 ${t}`;
  }

  /* 速度段的格式化（etaText 与 speedText 共用一个口径，两条路的"约 X MiB/s"长得一样） */
  function speedLine(speedBps) {
    if (!(speedBps > 0)) return "";
    return speedBps >= 1048576 ? (speedBps / 1048576).toFixed(1) + " MiB/s"
      : speedBps >= 1024 ? Math.round(speedBps / 1024) + " KiB/s"
        : Math.max(1, Math.round(speedBps)) + " B/s";
  }

  /* 只有速度、没有总大小时的口径：首次扫一个没扫过的目录给不出分母，
   * 进度退化为不定式，ETA 行如实只报速度——宁可少说，不编一个假剩余时间。 */
  function speedText(speedBps) {
    const sp = speedLine(speedBps);
    return sp ? "约 " + sp : "";
  }

  /* 扫描结语：一个数字 + 一句提醒，纯函数（好单测）。数字全部来自接口。
   * 不把绿灯和重复文件相加——两者可能重叠，相加会虚报，宁可分开说。 */
  function ovConclusion(g, y, rr, dupWaste) {
    if (!(g > 0) && !(dupWaste > 0)) {
      return rr + y > 0
        ? `这次没发现能直接清的：🟡 ${human(y)} 要你自己看一眼、🔴 ${human(rr)} 别手动删。`
        : "这次没发现可清理的内容——盘很干净。";
    }
    let s = "本次可清：";
    if (g > 0) s += `🟢 绿灯 <b>${human(g)}</b>`;
    if (dupWaste > 0) s += `${g > 0 ? " ＋ " : ""}重复文件最多 <b>${human(dupWaste)}</b>`;
    if (g > 0 && dupWaste > 0) s += "（可能重叠，别相加）";
    s += "；清完记得<b>清空回收站</b>才真正释放空间。";
    return s;
  }

  /* 扫描体检数据段（导出用）：用时、整体速度、文件/文件夹规模。
   * 数字全部来自内核 JSON（rep.scan.ms/total_ms + rep.stats）；缺字段就如实说"未记录"。
   * total_ms 含找重复文件的时间（勾了"同时找重复文件"才有），速度按总时长算，不掺水分。 */
  function scanStats(rep) {
    const sc = rep.scan || {};
    const st = rep.stats || {};
    /* 计时器精度约 15ms：小目录可能取到 0，如实写"不到 1 秒"而不是"0 毫秒" */
    const fmtMs = (ms) => (ms >= 1000 ? (ms / 1000).toFixed(1) + " 秒" : (ms > 0 ? ms + " 毫秒" : "不到 1 秒"));
    const speed = (sc.total_ms > 0 && st.total_size > 0) ? st.total_size / (sc.total_ms / 1000) : 0;
    return {
      used: sc.total_ms != null ? fmtMs(sc.total_ms) : "未记录",
      scanUsed: sc.ms != null ? fmtMs(sc.ms) : "未记录",
      speedText: speed > 0 ? speedLine(speed) : "未记录",
      files: st.files != null ? st.files.toLocaleString() : "未记录",
      dirs: st.dirs != null ? st.dirs.toLocaleString() : "未记录",
    };
  }

  /* ---------- 导出扫描结果（Markdown / CSV）----------
   * 数字全部来自 C 内核算出的报告 JSON（这里只做排版，不编任何数字）。
   * 为什么要它：写报告、交给别人看、留档——截图不如一份能粘进文档的表。 */
  function exportMd(rep) {
    const g = rep.tiers.green, y = rep.tiers.yellow, r = rep.tiers.red;
    const L = [];
    L.push("# cmchen Sonar 扫描报告", "");
    L.push(`- 生成时间：${new Date().toLocaleString()}`);
    L.push(`- 扫描范围：${rep.roots.join("、")}（模式：${{ full: "全盘", quick: "快速", custom: "自定义" }[rep.mode] || rep.mode}）`);
    L.push(`- 规模：${rep.stats.files.toLocaleString()} 个文件 · ${rep.stats.dirs.toLocaleString()} 个文件夹 · 共 ${human(rep.stats.total_size)}`);
    if (rep.stats.denied || rep.stats.truncated || rep.stats.excluded) {
      L.push(`- 跳过的：${rep.stats.denied} 处无权限 · ${rep.stats.truncated} 个联接/快捷方式 · ${rep.stats.excluded} 个系统目录按规则跳过`);
    }
    const stx = scanStats(rep);
    L.push(`- 本次扫描用时：${stx.scanUsed}（含找重复：${stx.used}） · 整体速度：约 ${stx.speedText}`);
    L.push("", "## 体检数据（这次扫描本身跑得怎么样）", "");
    L.push("| 指标 | 数值 |");
    L.push("|---|---|");
    L.push(`| 扫描用时（目录树） | ${stx.scanUsed} |`);
    L.push(`| 总用时（含找重复） | ${stx.used} |`);
    L.push(`| 整体速度 | 约 ${stx.speedText} |`);
    L.push(`| 文件数 | ${stx.files} |`);
    L.push(`| 文件夹数 | ${stx.dirs} |`);
    L.push(`| 扫描合计 | ${human(rep.stats.total_size)} |`);
    L.push("", "## 结论", "");
    L.push(ovConclusion(g.total, y.total, r.total, rep.dup_waste || 0).replace(/<\/?b>/g, ""));
    L.push("", "## 三盏灯（能不能删）", "");
    L.push("| 灯 | 类别 | 大小 | 位置数 | 能不能删 | 怎么删 |");
    L.push("|---|---|---|---|---|---|");
    const rowOf = (icon, it, can, how) => `| ${icon} | ${it.label} | ${human(it.size)} | ${it.places} | ${can} | ${how} |`;
    g.items.forEach((it) => L.push(rowOf("🟢", it, it.can_delete, it.how)));
    y.items.forEach((it) => L.push(rowOf("🟡", it, it.can_delete, it.how)));
    r.items.forEach((it) => L.push(rowOf("🔴", it, it.can_delete, it.how)));
    L.push("", `合计：🟢 ${human(g.total)} · 🟡 ${human(y.total)} · 🔴 ${human(r.total)}`);
    L.push("", "## 重复文件", "");
    if (rep.dup.groups > 0) {
      L.push(`共 ${rep.dup.groups} 组，处理掉最多可省约 ${human(rep.dup_waste)}。`, "");
      L.push("| 组 | 份数 | 单份大小 | 可省 | 建议保留 |");
      L.push("|---|---|---|---|---|");
      (rep.dup.items || []).forEach((grp) => {
        const mem = (m) => (typeof m === "string" ? m : m && m.path) || "";
        L.push(`| ${mem(grp.members[0]).split("/").pop()} | ${grp.members.length} | ${human(grp.size)} | ${human(grp.size * (grp.members.length - 1))} | ${mem(grp.members[0])} |`);
      });
    } else {
      L.push("这次扫描没发现重复文件。");
    }
    L.push("", "## 占地方最大的 20 个目录", "");
    L.push("| # | 大小 | 路径 |");
    L.push("|---|---|---|");
    (rep.top_dirs || []).forEach((it, i) => L.push(`| ${i + 1} | ${human(it.size)} | ${it.path} |`));
    L.push("", "## 说明", "");
    L.push("- 所有数字来自扫描那一刻的快照；删掉东西后请重新扫描刷新。");
    L.push("- 删除只进回收站；**清空回收站才真正释放空间**。");
    L.push("- 本报告由 cmchen Sonar 生成（纯 C 内核 + 本机界面，无联网）。");
    return L.join("\n") + "\n";
  }

  function exportCsv(rep) {
    const esc2 = (v) => {
      let s = String(v == null ? "" : v);
      /* 表格公式注入防线：= + - @ 开头的单元格先加一个前导单引号（Excel 里显示不变、
       * 但不会再被当公式求值）；文件名/路径都是被扫描目录里的不可信输入。 */
      if (/^[=+\-@]/.test(s)) s = "'" + s;
      return `"${s.replace(/"/g, '""')}"`;
    };
    const L = ["区段,项目,大小(字节),大小,位置数,备注"];
    L.push(["总览", "扫描合计", rep.stats.total_size, human(rep.stats.total_size), "", rep.roots.join(" ")].map(esc2).join(","));
    {
      const stx = scanStats(rep);
      const sp = (stx.speedText === "未记录") ? "" : stx.speedText;
      L.push(["体检数据", "扫描用时（目录树）", "", stx.scanUsed, "", ""].map(esc2).join(","));
      L.push(["体检数据", "总用时（含找重复）", "", stx.used, "", ""].map(esc2).join(","));
      L.push(["体检数据", "整体速度", "", sp, "", "按总时长折算"].map(esc2).join(","));
    }
    const tiers = [["🟢 可自动清理", rep.tiers.green], ["🟡 需人工判断", rep.tiers.yellow], ["🔴 谨慎清理", rep.tiers.red]];
    tiers.forEach(([nm, t]) => {
      L.push(["三盏灯", nm, t.total, human(t.total), (t.items || []).length, ""].map(esc2).join(","));
      (t.items || []).forEach((it) => {
        L.push(["三盏灯·明细", it.label, it.size, human(it.size), it.places, it.how].map(esc2).join(","));
      });
    });
    L.push(["重复文件", "可省合计", rep.dup_waste || 0, human(rep.dup_waste || 0), rep.dup.groups || 0, ""].map(esc2).join(","));
    (rep.dup.items || []).forEach((grp) => {
      const mem = (m) => (typeof m === "string" ? m : m && m.path) || "";
      L.push(["重复文件·组", mem(grp.members[0]), grp.size, human(grp.size), grp.members.length,
              "可省 " + human(grp.size * (grp.members.length - 1))].map(esc2).join(","));
    });
    (rep.top_dirs || []).forEach((it, i) => {
      L.push(["最大目录", it.path, it.size, human(it.size), "", "第 " + (i + 1) + " 名"].map(esc2).join(","));
    });
    return "\ufeff" + L.join("\r\n") + "\r\n";   /* 带 BOM：Excel 打开中文不乱码 */
  }

  /* 总览该展示什么：随扫描模式走（纯函数：喂报告头 + 系统盘表，返回分派结果）
   * - full  ：扫的是本地固定盘（plan 的口径）→ 返回"扫到的盘"一览 + 合计；
   * - quick ：扫的是一块盘（C 盘减系统目录）→ 返回这块盘；
   * - custom：扫的是一个目录 → 只看"这个目录占了多少"，不拿任何盘来比。
   * 数字只做摘取与求和；拿不到盘表时退回一块空盘（调用方如实显示 0），不编数。 */
  function overviewScope(rep, disks) {
    const list = (disks || []).filter((d) => d && d.total > 0);
    const driveOf = (root) => {
      const m = String(root || "").match(/^([A-Za-z]):/);
      return m ? m[1].toUpperCase() + ":" : "";
    };
    const st = (rep && rep.stats) || {};
    if (!rep || rep.mode === "custom") {
      return { kind: "dir", dirBytes: st.total_size || 0, files: st.files || 0, dirs: st.dirs || 0 };
    }
    const isFull = rep.mode === "full";
    const picked = [];
    ((rep.roots) || []).forEach((root) => {
      const L = driveOf(root);
      if (!L) return;
      const d = list.find((x) => String(x.letter || "").toUpperCase().startsWith(L) &&
                                (!isFull || x.type === "fixed"));
      if (d && picked.indexOf(d) < 0) picked.push(d);
    });
    if (!picked.length) {
      const empty = { letter: "", total: 0, used: 0, free: 0 };
      return isFull ? { kind: "disks", disks: [empty], sum: empty }
                    : { kind: "disk", disk: empty };
    }
    if (!isFull) return { kind: "disk", disk: picked[0] };
    const sum = picked.reduce((a, d) => ({
      total: a.total + (d.total || 0), used: a.used + (d.used || 0), free: a.free + (d.free || 0),
    }), { total: 0, used: 0, free: 0 });
    return { kind: "disks", disks: picked, sum: sum };
  }

  var api = {
    human: human,
    speedSample: speedSample,
    etaText: etaText,
    speedText: speedText,
    ovConclusion: ovConclusion,
    overviewScope: overviewScope,
    scanStats: scanStats,
    exportMd: exportMd,
    exportCsv: exportCsv,
  };
  if (typeof module !== "undefined" && module.exports) module.exports = api;
  for (var k in api) root[k] = api[k];
})(typeof window !== "undefined" ? window : globalThis);
