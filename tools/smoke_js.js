#!/usr/bin/env node
/* ==========================================================================
   cmchen Sonar · 前端冒烟（纯 Node，零依赖）
   跑法: node tools/smoke_js.js

   借鉴 D:\项目\串口\tests\smoke.js 的写法：它防的是两类"页面整个坏掉"的问题，
   而这两类恰恰是这个项目真踩过的：

   1. **运行时引用错误**：`app.js` 里写错一个名字，语法没问题，浏览器一打开就白屏。
      我们撞过的两个真例子：改名后残留的 `"toplists"`（点扫描按钮直接抛异常）、
      合并栏目时被删掉的 `#rescan`（`$(...)` 为 null，一行异常带走整个脚本）。
   2. **元素 id 对不上**：`app.js` 找 `#rescan`，而 HTML 里只有 `#side-rescan`。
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
const APP = fs.readFileSync(path.join(ROOT, "web", "app.js"), "utf8");

let pass = 0, fail = 0;
const ok = (name, cond, detail) => {
  if (cond) { pass++; console.log("PASS js_" + name); }
  else { fail++; console.log("FAIL js_" + name + (detail ? " :: " + detail : "")); }
};

// ---------- 1. 语法（引用错误在浏览器里就是白屏；这里先把"解析不了"挡掉） ----------
for (const f of ["web/pure.js", "web/app.js"]) {
  const src = fs.readFileSync(path.join(ROOT, f), "utf8");
  try { new vm.Script(src, { filename: f }); ok("syntax_" + path.basename(f), true); }
  catch (e) { ok("syntax_" + path.basename(f), false, e.message); }
}

// ---------- 2. 元素 id 对账 ----------
const htmlIds = new Set([...IDX.matchAll(/\bid="([^"]+)"/g)].map((m) => m[1]));// app.js 自己渲染出来的 id（模板串里的 id="x"）也算存在
const jsIds = new Set([...APP.matchAll(/\bid="([^"{$]+)"/g)].map((m) => m[1]));
// 以及它运行时建出来的（el.id = "x" / .id = 'x'）
for (const m of APP.matchAll(/\.id\s*=\s*["']([^"'{}$]+)["']/g)) jsIds.add(m[1]);
// app.js 里用到的 id：$("x") / on("x", …) / show("x", …) / getElementById("x")
const used = new Set();
for (const re of [/\$\("([^"]+)"\)/g, /\bon\("([^"]+)"/g, /\bshow\("([^"]+)"/g,
                  /getElementById\("([^"]+)"\)/g]) {
  for (const m of APP.matchAll(re)) used.add(m[1]);
}
const missing = [...used].filter((id) => !htmlIds.has(id) && !jsIds.has(id));
ok("ids_match", missing.length === 0,
   "app.js 用到但页面里没有（也不是它自己渲染的）：" + missing.join(", "));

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

// ---------- 3. 纯函数：已知用例 ----------
const pure = require(path.join(ROOT, "web", "pure.js"));
ok("eta_known_cases",
   pure.etaText(500, 1000, 100) === "约 100 B/s · 还剩 5 秒" &&
   pure.etaText(0, 1000, 0) === "" &&
   pure.etaText(1000, 1000, 100) === "" &&
   pure.etaText(0, 10485760, 2097152) === "约 2.0 MB/s · 还剩 5 秒",
   JSON.stringify([pure.etaText(500, 1000, 100), pure.etaText(0, 10485760, 2097152)]));
ok("speed_known_cases",
   pure.speedSample(0, 1000, 500, 2000) === 500 &&
   pure.speedSample(500, 2000, 400, 3000) === -1 &&   // 字节倒退 → 没有
   pure.speedSample(null, null, 100, 100) === -1,     // 样本不足 → 没有
   "speedSample 的退化输入没返回 -1");
ok("human_units", pure.human(0) === "0 B" && pure.human(1536) === "1.5 KB" &&
   pure.human(1048576) === "1.0 MB", [pure.human(0), pure.human(1536), pure.human(1048576)].join("/"));
// 结语：不许把绿灯和重复文件相加（会重叠虚报）；两样都没有就说"干净"
const concl = pure.ovConclusion(100, 0, 0, 50);
ok("conclusion_no_sum", concl.indexOf("150") < 0 && concl.indexOf("重叠") >= 0, concl);
ok("conclusion_clean", pure.ovConclusion(0, 0, 0, 0).indexOf("干净") >= 0,
   pure.ovConclusion(0, 0, 0, 0));

console.log();
if (fail) { console.log("JS SMOKE FAILED: " + fail + " (pass=" + pass + ")"); process.exit(1); }
console.log("JS SMOKE PASS (pass=" + pass + ")");
