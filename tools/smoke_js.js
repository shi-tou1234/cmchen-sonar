#!/usr/bin/env node
/* ==========================================================================
   cmchen Sonar · 前端冒烟（纯 Node，零依赖）
   跑法: node tools/smoke_js.js

   借鉴 D:\项目\串口\tests\smoke.js 的写法：它防的是两类"页面整个坏掉"的问题，
   而这两类恰恰是这个项目真踩过的：

   1. **运行时引用错误**：前端脚本里写错一个名字，语法没问题，浏览器一打开就白屏。
      我们撞过的两个真例子：改名后残留的 `"toplists"`（点扫描按钮直接抛异常）、
      合并栏目时被删掉的 `#rescan`（`$(...)` 为 null，一行异常带走整个脚本）。
   2. **元素 id 对不上**：前端脚本找 `#rescan`，而 HTML 里只有 `#side-rescan`。
      浏览器里的表现是"某个按钮点了没反应"，不报错——更难发现。

   还有第 3 条：**纯函数**（web/pure.js）在 Node 里跑已知用例——它们算错了不会报错，
   只会让页面上出现一个假数字。

   ⚠️ 边界（照抄那份的诚实口径）：不做 DOM 解析、不画 canvas、不起浏览器。
   它只回答「能不能跑完、命名对不对、纯函数算得对不对」，不回答「画得好不好看」。
   ========================================================================== */
"use strict";

const assert = require("assert");
const fs = require("fs");
const path = require("path");
const vm = require("vm");

const ROOT = path.join(__dirname, "..");
const IDX = fs.readFileSync(path.join(ROOT, "web", "index.html"), "utf8");
// 拆成多份后：前端 = 这份清单（顺序与 index.html 的 <script> 一致）
const UI_SCRIPTS = ["web/pure.js", "web/app.js", "web/ui.js", "web/scan.js", "web/panels.js", "web/panel_tm.js", "web/algo_scenes.js", "web/algo_demo.js", "web/actions.js"];
const UI_ONLY = ["web/app.js", "web/ui.js", "web/scan.js", "web/panels.js", "web/panel_tm.js", "web/algo_scenes.js", "web/algo_demo.js", "web/actions.js"];
const APP = UI_ONLY.map((f) => fs.readFileSync(path.join(ROOT, f), "utf8")).join("\n");

let pass = 0, fail = 0;
const ok = (name, cond, detail) => {
  if (cond) { pass++; console.log("PASS js_" + name); }
  else { fail++; console.log("FAIL js_" + name + (detail ? " :: " + detail : "")); }
};

// ---------- 1. 语法（引用错误在浏览器里就是白屏；这里先把"解析不了"挡掉） ----------
for (const f of UI_SCRIPTS) {
  const src = fs.readFileSync(path.join(ROOT, f), "utf8");
  try { new vm.Script(src, { filename: f }); ok("syntax_" + path.basename(f), true); }
  catch (e) { ok("syntax_" + path.basename(f), false, e.message); }
}

// ---------- 2. 元素 id 对账 ----------
const htmlIds = new Set([...IDX.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));// app.js 自己渲染出来的 id（模板串里的 id="x"）也算存在
const jsIds = new Set([...APP.matchAll(/\bid="([^"{$]+)"/g)].map((m) => m[1]));
// 以及它运行时建出来的（el.id = "x" / .id = 'x'）
for (const m of APP.matchAll(/\.id\s*=\s*["']([^"'{}$]+)["']/g)) jsIds.add(m[1]);
// 前端脚本里用到的 id：$("x") / on("x", …) / show("x", …) / getElementById("x")
const used = new Set();
for (const re of [/\$\("([^"]+)"\)/g, /\bon\("([^"]+)"/g, /\bshow\("([^"]+)"/g,
                  /getElementById\("([^"]+)"\)/g]) {
  for (const m of APP.matchAll(re)) used.add(m[1]);
}
const missing = [...used].filter((id) => !htmlIds.has(id) && !jsIds.has(id));
ok("ids_match", missing.length === 0,
   "前端脚本用到但页面里没有（也不是它自己渲染的）：" + missing.join(", "));

// ---------- 2.5 系统架构入口（死按钮防线） ----------
// ids_match 只能抓"JS 找的 id 页面里没有"，抓不到反方向：页面按钮还在、
// 接线却被删了（on() 对缺失元素静默跳过 = 用户点了没反应、还不报错）。
// 这条把三件套钉死：按钮在、弹层在、app.js 真的接了线。
// 接线检测前先剥注释：否则把 on(...) 注释掉文本还在，断言会假绿（负向测试实测抓到过这个漏）。
const archSrc = APP
  .replace(/\/\*[\s\S]*?\*\//g, "")            /* 块注释 */
  .split("\n").map((l) => l.replace(/\/\/.*$/, "")).join("\n");   /* 行注释（URL 里的 // 无所谓：那几行不会含接线语句） */
const archParts = {
  btn: htmlIds.has("arch-btn"),
  overlay: htmlIds.has("arch-overlay"),
  wired: /\bon\("arch-btn"/.test(archSrc) && /\bon\("arch-close"/.test(archSrc) && /\bon\("arch-done"/.test(archSrc),
};
ok("arch_wired", Object.values(archParts).every(Boolean),
   "系统架构入口缺一环（缺环即「点了没反应」）：" + JSON.stringify(archParts));

// ---------- 2.6 去重显示防线（"假死相"的回归闸门） ----------
// 全盘+重复时去重阶段字节计数冻结，曾把速度算成假的"1B/s"、百分比写死 100% 一停半小时。
// 盯三条：不许写死 dedup=100、prog-eta 在去重段必须留空、进度必须用整机两幕计数
//（初筛 X/Y → 校验 A/B），不许再按"完成几块盘"给台阶。
const dedupParts = {
  noFake100: !/=== "dedup" \? 100/.test(archSrc),
  etaFrozen: /\$\("prog-eta"\)\.textContent = ""/.test(archSrc),
  overallSteps: /st\.dup_c1_done/.test(archSrc) && /st\.dup_c2_done/.test(archSrc)
    && !/Math\.round\(9 \* st\.roots_done/.test(archSrc),
  // 跳过去重时不许谎报"正在找重复文件"：report 相要有独立文案，ETA 同样留空
  reportPhase: /"正在整理报告/.test(archSrc) && /st\.phase === "dedup" \|\| st\.phase === "report"/.test(archSrc),
};
ok("dedup_display", Object.values(dedupParts).every(Boolean),
   "去重显示防线缺一环（缺环即回归「100% + 1B/s 假死相」或「按块盘跳进度」）：" + JSON.stringify(dedupParts));

// ---------- 2.7 绿灯一键清理 ----------
// 绿灯是唯一"删了不心疼"的一档，给一键入口；但批量只许走回收站——
// 不可逆的永久删除必须留在单行按钮上（一键批量做不可逆的事是误点放大器）。
const gbStart = archSrc.indexOf("function greenBulkBar");
const gbBody = gbStart >= 0 ? archSrc.slice(gbStart, archSrc.indexOf("function renderTiers", gbStart)) : "";
const bulkParts = {
  greenBulkWired: gbStart >= 0 && /greenBulkBar\(items, total\)/.test(archSrc),
  bulkRecycleOnly: gbBody.indexOf("deleteRow(") >= 0 && gbBody.indexOf("doPurge(") < 0,
  bulkLatched: /twoStep\(btn, async/.test(gbBody),
};
ok("green_bulk", Object.values(bulkParts).every(Boolean),
   "绿灯一键清理缺环（缺环即点了没反应、或给了一键永久删除这种危险入口）：" + JSON.stringify(bulkParts));

// index.html 里引的脚本文件必须真的存在（漏打包 = 白屏）
const scripts = [...IDX.matchAll(/<script src="\/([^"]+)"/g)].map((m) => m[1]);
const absent = scripts.filter((s) => !fs.existsSync(path.join(ROOT, "web", s)));
ok("scripts_exist", absent.length === 0, "页面引了但不存在的脚本：" + absent.join(", "));

// 内嵌资源清单（embed_assets.py 是写死的列表）：web/ 里给界面用的文件一个都不能漏
const embed = fs.readFileSync(path.join(ROOT, "tools", "embed_assets.py"), "utf8");
const listed = [...embed.matchAll(/\("([^"]+)",\s*"ds_web_/g)].map((m) => m[1]);
const not_listed = scripts.filter((s) => !listed.includes(s));
ok("embedded_scripts", not_listed.length === 0,
   "页面要加载但没进内嵌清单（exe 里会白屏）：" + not_listed.join(", "));

// 拆开之后防止再长回巨型单件（2026-10-05 审查修订）：闸门从"行数"改成"字节数"，
// 并覆盖 web/** 全部界面文件（此前 .css/.html 完全裸奔；行数闸门也挡不住用超长单行堆出的体积）。
const SIZE_LIMIT = { ".js": 32 * 1024, ".css": 80 * 1024, ".html": 30 * 1024 };
const fat = [];
for (const f of fs.readdirSync(path.join(ROOT, "web"))) {
  const ext = path.extname(f);
  if (!SIZE_LIMIT[ext]) continue;
  const n = fs.statSync(path.join(ROOT, "web", f)).size;
  if (n > SIZE_LIMIT[ext]) fat.push(f + "=" + n + "B>" + SIZE_LIMIT[ext] + "B");
}
ok("file_sizes", fat.length === 0, "界面文件体积超限（防巨无霸回潮）：" + fat.join(", "));

// 悬空关键帧（2026-10-05 审查实锤类）：animation 引用的名字必须在 style.css 里
// 有对应 @keyframes——.toast::after 曾引用不存在的 toast-life，倒计时条画出来却
// 从不缩（一根撒谎的进度条）。这类"引用不存在"从此自动变红。
{
  const cssText = fs.readFileSync(path.join(ROOT, "web", "style.css"), "utf8");
  const defined = new Set([...cssText.matchAll(/@keyframes\s+([A-Za-z0-9_-]+)/g)].map((m) => m[1]));
  // ds-reveal 一类关键帧由脚本按按钮位置动态拼出来（app.js），定义域要算上全部前端 JS
  for (const f of fs.readdirSync(path.join(ROOT, "web"))) {
    if (!f.endsWith(".js")) continue;
    const js = fs.readFileSync(path.join(ROOT, "web", f), "utf8");
    for (const m of js.matchAll(/@keyframes\s+([A-Za-z0-9_-]+)/g)) defined.add(m[1]);
  }
  const used = new Set([...cssText.matchAll(/animation(?:-name)?:\s*([A-Za-z0-9_-]+)/g)]
    .map((m) => m[1]).filter((n) => n !== "none" && n !== "var"));
  const dangling = [...used].filter((n) => !defined.has(n));
  ok("css_keyframes_defined", dangling.length === 0,
     "animation 引用了不存在的关键帧：" + dangling.join(", "));
}

// ---------- 3. 纯函数：已知用例 ----------
const pure = require(path.join(ROOT, "web", "pure.js"));

// 算法演示：帧生成器必须真能跑（Node 下无 DOM 时 algo_demo.js 导出它们）——
// 四个演示各自"帧数够、每帧有说明、关键不变量成立"，跑挂/跑空/跑疯都在这里变红。
{
  const ad = require(path.join(ROOT, "web", "algo_scenes.js"));
  let okAll = true, det = [];
  const names = ["scan", "topk", "tm", "dup"];
  for (const n of names) {
    const frames = ad[n]();
    if (!(frames.length >= 3)) { okAll = false; det.push(n + "=frames:" + frames.length); }
    if (!frames.every((f) => typeof f.cap === "string" && f.cap.length > 5)) { okAll = false; det.push(n + "=cap"); }
  }
  const sc = ad.scan();
  if (!(sc.some((f) => f.trunc === 1))) { okAll = false; det.push("scan=trunc"); }
  const tk = ad.topk();
  if (!tk.every((f) => f.heap.length <= 3)) { okAll = false; det.push("topk=K"); }
  const tm = ad.tm();
  if (tm[tm.length - 1].rects.length !== 6) { okAll = false; det.push("tm=cover"); }
  if (ad.dup().length < 5) { okAll = false; det.push("dup=stages"); }
  ok("algo_demo_frames", okAll, "算法演示帧生成失败： " + det.join(", "));
}
ok("eta_known_cases",
   pure.etaText(500, 1000, 100) === "约 100 B/s · 还剩 5 秒" &&
   pure.etaText(0, 1000, 0) === "" &&
   pure.etaText(1000, 1000, 100) === "" &&
   pure.etaText(0, 10485760, 2097152) === "约 2.0 MiB/s · 还剩 5 秒",
   JSON.stringify([pure.etaText(500, 1000, 100), pure.etaText(0, 10485760, 2097152)]));
ok("speed_known_cases",
   pure.speedSample(0, 1000, 500, 2000) === 500 &&
   pure.speedSample(500, 2000, 400, 3000) === -1 &&   // 字节倒退 → 没有
   pure.speedSample(null, null, 100, 100) === -1,     // 样本不足 → 没有
   "speedSample 的退化输入没返回 -1");
ok("human_units", pure.human(0) === "0 B" && pure.human(1536) === "1.5 KiB" &&
   pure.human(1048576) === "1.0 MiB", [pure.human(0), pure.human(1536), pure.human(1048576)].join("/"));
// 结语：不许把绿灯和重复文件相加（会重叠虚报）；两样都没有就说"干净"
const concl = pure.ovConclusion(100, 0, 0, 50);
ok("conclusion_no_sum", concl.indexOf("150") < 0 && concl.indexOf("重叠") >= 0, concl);
ok("conclusion_clean", pure.ovConclusion(0, 0, 0, 0).indexOf("干净") >= 0,
   pure.ovConclusion(0, 0, 0, 0));

// 总览展示范围随扫描模式走：全盘=各盘一览（不再只拿 C 盘当主角）、快速=那一块盘、
// 自定义=只看目录占用（纯函数已知用例；数字全部来自入参）
const disksFix = [
  { letter: "C:\\", type: "fixed", total: 1000, used: 700, free: 300 },
  { letter: "D:\\", type: "fixed", total: 500, used: 100, free: 400 },
  { letter: "E:\\", type: "removable", total: 64, used: 10, free: 54 },
];
const scFull = pure.overviewScope({ mode: "full", roots: ["C:\\", "D:\\"], stats: {} }, disksFix);
const scQuick = pure.overviewScope({ mode: "quick", roots: ["C:\\"], stats: {} }, disksFix);
const scCustom = pure.overviewScope({ mode: "custom", roots: ["D:\\项目"], stats: { total_size: 123, files: 4, dirs: 2 } }, disksFix);
ok("overview_scope",
  scFull.kind === "disks" && scFull.disks.length === 2 && scFull.sum.total === 1500 && scFull.sum.used === 800 &&
  scQuick.kind === "disk" && scQuick.disk.letter === "C:\\" &&
  scCustom.kind === "dir" && scCustom.dirBytes === 123 && scCustom.files === 4,
  "总览展示范围不对（全盘应各盘一览/快速应单盘/自定义应只看目录）：" +
  JSON.stringify([scFull.kind, scFull.disks.length, scFull.sum, scQuick.kind, scCustom.kind, scCustom.dirBytes]));

// 导出 CSV 的公式注入防线：= + - @ 开头的名字加前导单引号（Excel 里显示不变、不执行公式）
const csvRep = {
  stats: { total_size: 123 }, roots: ["X:/proj"], scan: {},
  tiers: { green: { total: 0, items: [] }, yellow: { total: 0, items: [] }, red: { total: 0, items: [] } },
  dup: { groups: 0, items: [] }, dup_waste: 0,
  top_dirs: [{ path: "=1+1", size: 1 }],
};
const csvOut = pure.exportCsv(csvRep);
ok("csv_formula_guard", csvOut.indexOf("\"'=1+1\"") >= 0,
   "CSV 未中和 = 前缀（公式注入）：" +
   JSON.stringify(csvOut.split("\n").filter((l) => l.indexOf("1+1") >= 0)));

// 栏目切换不再做"编号飞行"共享元素：侧栏编号牌不许再挂快照名（方向位移保留）。
// 那条"小数字从侧边栏飞到页面眉标"的过渡是用户点名要去掉的。
const uiMotionParts = {
  noCarry: !/viewTransitionName/.test(archSrc),
  panelShiftKept: /--vt-shift/.test(archSrc),
};
ok("ui_motion", Object.values(uiMotionParts).every(Boolean),
   "动效约束缺环（编号飞行残留 / 方向位移被删）：" + JSON.stringify(uiMotionParts));

console.log();
if (fail) { console.log("JS SMOKE FAILED: " + fail + " (pass=" + pass + ")"); process.exit(1); }
console.log("JS SMOKE PASS (pass=" + pass + ")");
