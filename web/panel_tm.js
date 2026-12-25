/* panel_tm.js —— 空间地图面板（从 panels.js 拆出，2026-10-05 审查 P1/27：
 * 单文件 700 行闸门告急、且树图与其余面板本就无耦合）。
 * 布局在 C 侧算（squarified），这里只负责画、提示与下钻；加载顺序无所谓——
 * 所有引用（$、esc、human、REDUCED…）都是全局，调用发生在运行时。
 */

/* ---------- 空间地图（面积＝大小，颜色＝能不能删）----------
 * 布局在 C 侧算（squarified，1000×600 逻辑坐标），前端只负责画和点：不重新分配面积、
 * 不自己编数字。面积诚实是这个功能存在的唯一理由——扫一眼就知道谁最占地方。 */
const TM_CLS = { green: "tm-green", yellow: "tm-yellow", red: "tm-red", none: "tm-none" };
let tmRoots = [], tmRootAbs = "", tmPath = "", tmTotal = 1;
const tmNorm = (p) => String(p == null ? "" : p).replace(/\\/g, "/").replace(/\/+$/, "").toLowerCase();
const tmBase = (p) => { const s = String(p).split(/[\\/]/).filter(Boolean); return s.length ? s[s.length - 1] : String(p); };
const tmSegs = (p) => String(p).split(/[\\/]/).filter(Boolean);

/* SVG 里没有 text-overflow：按方块宽度自己裁字数，宁可少写几个字也不要压到框外 */
function tmClip(s, n) {
  s = String(s == null ? "" : s);
  if (n <= 0) return "";
  return s.length <= n ? s : (n <= 1 ? "…" : s.slice(0, n - 1) + "…");
}

async function renderTreemap(rep) {
  tmRoots = (rep && rep.roots ? rep.roots : []).slice();
  tmRootAbs = "";
  await tmDraw(tmRoots[0] || "");
}

let tmRequest = 0, tmTipFrame = 0, tmTipItem = null, tmPointer = null;

function tmHideTip() {
  cancelAnimationFrame(tmTipFrame);
  tmTipFrame = 0;
  tmTipItem = tmPointer = null;
  $("tm-tip").classList.add("hidden");
}

/* 同一格内移动只改位置，鼠标事件再密也只在下一帧读一次布局。 */
function tmTip(ev, it) {
  tmPointer = { clientX: ev.clientX, clientY: ev.clientY, it };
  if (tmTipFrame) return;
  tmTipFrame = requestAnimationFrame(() => {
    tmTipFrame = 0;
    const tip = $("tm-tip");
    if (tmTipItem !== tmPointer.it) {
      tmTipItem = tmPointer.it;
      tmTipContent(tip, tmTipItem);
    }
    tmTipPosition(tip, tmPointer);
  });
}

function tmTipContent(tip, it) {
  const pct = (it.size / tmTotal * 100).toFixed(1);
  const TIER_TXT = { green: "可自动清理", yellow: "需人工判断", red: "谨慎清理" };
  const what = it.agg ? "其余项合在一起（点开看这一层的清单）"
    : it.dir ? (TIER_TXT[it.tier]
        ? `📁 文件夹：里面主要是「${TIER_TXT[it.tier]}」的东西${it.approx ? "（大致）" : ""}——点它钻进去`
        : "📁 文件夹：里面没什么可清的——点它钻进去")
      : it.tier === "green" ? "🟢 可自动清理"
        : it.tier === "yellow" ? "🟡 需人工判断"
          : it.tier === "red" ? "🔴 谨慎清理" : "其他文件";
  tip.innerHTML = `<b>${esc(it.name)}</b><span>${human(it.size)} · 占这一层 ${pct}%</span><span>${what}</span>`;
  tip.classList.remove("hidden");
}

function tmTipPosition(tip, ev) {
  const wrap = tip.parentElement.getBoundingClientRect();
  const w = tip.offsetWidth, h = tip.offsetHeight;
  let x = ev.clientX - wrap.left + 14, y = ev.clientY - wrap.top + 14;
  if (x + w > wrap.width - 4) x = Math.max(4, wrap.width - w - 4);
  if (y + h > wrap.height - 4) y = Math.max(4, ev.clientY - wrap.top - h - 12);
  tip.style.left = x + "px";
  tip.style.top = y + "px";
}

/* 下钻的"放大镜推进"：把被点的那一格等比放大到盖住整个画布，动画收了再换内容。
 * 用 SVG 用户坐标（1000×600），transform-origin 放在画布中心，纯 transform 不动布局。
 * tm-zoom 类不在这儿摘：放大状态一直保持到 tmDraw 拿到新内容画完为止——
 * 否则动画一收（300ms）、接口还没回（大树能到秒级），画布会先弹回旧布局再换，
 * 闪一下"退回去了"。现在等待期间就是"停在放大的那一格上"，语义也更顺。 */
function tmZoom(g, it, done) {
  if (REDUCED || !g || it.w <= 0 || it.h <= 0) { done(); return; }
  const svg = $("tm-svg");
  const k = Math.max(1000 / it.w, 600 / it.h);
  const cx = it.x + it.w / 2, cy = it.y + it.h / 2;
  svg.classList.add("tm-zoom");
  g.classList.add("hot");
  g.style.transformOrigin = "500px 300px";
  g.style.transform = `translate(${(-(cx - 500) * k).toFixed(1)}px, ${(-(cy - 300) * k).toFixed(1)}px) scale(${k.toFixed(3)})`;
  const request = ++tmRequest;
  setTimeout(() => { if (request === tmRequest) done(); }, 300);
}

async function tmDraw(path, opt) {
  // 连点不同根目录或面包屑时，以最后一次选择为准。
  const request = ++tmRequest;
  const [r, t] = await api("/api/treemap?path=" + encodeURIComponent(path));
  if (request !== tmRequest) return;
  tmHideTip();
  const svg = $("tm-svg");
  svg.classList.remove("tm-hot");
  svg.classList.remove("tm-zoom");   /* 新内容到了（或失败了）才解除放大态，见 tmZoom 注释 */
  if (!r.ok) {
    const msg = (() => { try { return JSON.parse(t).error; } catch (e) { return "打不开"; } })();
    svg.innerHTML = `<text x="500" y="300" class="tm-empty">这里画不出来：${esc(msg)}</text>`;
    return;
  }
  const d = JSON.parse(t);
  tmPath = d.path;
  tmTotal = d.total > 0 ? d.total : 1;   /* 只用它做比例分母：0 字节目录别写出 1 B 这种假数字 */

  /* 这一层是不是某个扫描根？是就记下它的绝对路径——面包屑的 ⌂ 才有地方可回。
   * 自定义扫描的 roots 是相对写法（如 tests/fixture_data/fixture），接口回显的是绝对路径，
   * 所以用"结尾匹配"来认。 */
  const dp = tmNorm(d.path);
  const isRoot = (rp) => tmNorm(rp) && dp === tmNorm(rp);
  if (tmRoots.some(isRoot) || !tmRoots.length) tmRootAbs = d.path;

  /* 根切换：全盘扫描有好几个盘时才出现 */
  const roots = $("tm-roots");
  roots.innerHTML = tmRoots.length > 1
    ? tmRoots.map((rp) => `<button class="chip${isRoot(rp) ? " cur" : ""}" data-p="${esc(rp)}">${esc(tmBase(rp))}</button>`).join("")
    : "";
  roots.querySelectorAll(".chip").forEach((b) => { b.onclick = () => tmDraw(b.dataset.p); });

  /* 面包屑：⌂ 盘根 → 一层层点到当前；末尾给一个"看这一层清单"（文件级操作都在清单里） */
  const rootAbs = tmRootAbs || tmRoots[0] || d.path;
  const rn = tmSegs(rootAbs).length;
  const all = tmSegs(d.path);
  const rel = tmNorm(d.path).startsWith(tmNorm(rootAbs)) && rn <= all.length ? all.slice(rn) : all.slice(-1);
  const prefix = all.slice(0, all.length - rel.length);
  let crumbs = `<span class="crumb${rel.length ? "" : " cur"}" data-p="${esc(rootAbs)}">⌂ ${esc(tmBase(rootAbs))}</span>`;
  rel.forEach((sg, i) => {
    prefix.push(sg);
    const cur = i === rel.length - 1;
    crumbs += ` <span class="crumb-sep">›</span> <span class="crumb${cur ? " cur" : ""}" data-p="${esc(cur ? d.path : prefix.join("/"))}">${esc(sg)}</span>`;
  });
  crumbs += ` <button class="ghost-btn mini" id="tm-list">看这一层的清单</button>`;
  $("tm-crumbs").innerHTML = crumbs;
  $("tm-crumbs").querySelectorAll(".crumb:not(.cur)").forEach((el) => {
    const go = () => tmDraw(el.dataset.p, { back: true });
    el.onclick = go;
    kbClick(el, go);   /* 键盘可达（P1-16） */
  });
  $("tm-list").onclick = () => browse(d.path);

  /* 画方块：退化矩形（宽或高为 0，0 字节项）不画也不报错 */
  const cells = d.items.filter((it) => it.w > 0 && it.h > 0);
  if (!cells.length) {
    svg.innerHTML = `<text x="500" y="300" class="tm-empty">这一层没有能画的东西</text>`;
  } else {
    svg.innerHTML = cells.map((it, i) => {
      /* 文件夹也按「里面最主要的那一档」上色；只有里面没什么可清的文件夹才是蓝灰 */
      const tcls = it.tier && it.tier !== "none" ? (TM_CLS[it.tier] || "") : "";
      const cls = it.agg ? "tm-agg" : (tcls || (it.dir ? "tm-dir" : "tm-none"));
      const pct = (it.size / tmTotal * 100).toFixed(1);
      /* 标签规则（照着树图通行做法）：放不下就不写，别让字压到别的块上 */
      const ico = it.dir ? "📁 " : "";   /* 文件夹加个图标：颜色说的是"里面有什么"，图标说的是"这是文件夹" */
      const name = it.w >= 56 && it.h >= 22
        ? ico + tmClip(it.name, Math.floor((it.w - 18) / 7.4) - (it.dir ? 2 : 0)) : "";
      const big = it.w >= 26 && it.h >= 20;          /* 够大才画那圈发丝描边 */
      const sized = it.w >= 78 && it.h >= 46;        /* 尺寸标右下角，够高才不至于和名字挤在一起 */
      let g = `<g class="tm-cell ${cls}" data-i="${i}" data-dir="${it.dir ? 1 : 0}"` +
        ` data-agg="${it.agg ? 1 : 0}" tabindex="0" role="button"` +
        ` aria-label="${esc(it.name)} ${human(it.size)}，占这一层 ${pct}%">` +
        `<rect class="tm-f" x="${it.x}" y="${it.y}" width="${it.w}" height="${it.h}" rx="3"` +
        ` style="--d:${Math.min(i * 18, 400)}ms"></rect>`;
      if (big) {
        g += `<rect class="tm-l" x="${(it.x + 1.5).toFixed(1)}" y="${(it.y + 1.5).toFixed(1)}"` +
          ` width="${Math.max(0, it.w - 3)}" height="${Math.max(0, it.h - 3)}" rx="2"></rect>`;
      }
      if (name) g += `<text class="tm-n" x="${it.x + 9}" y="${it.y + 18}">${esc(name)}</text>`;
      if (sized) g += `<text class="tm-s" x="${it.x + it.w - 9}" y="${it.y + it.h - 8}" text-anchor="end">${human(it.size)}</text>`;
      g += `<title>${esc(it.name)} · ${human(it.size)} · 占这一层 ${pct}%${it.agg ? " · 其余项合在一起" : ""}</title></g>`;
      return g;
    }).join("");
    svg.querySelectorAll("g.tm-cell").forEach((g) => {
      const it = cells[+g.dataset.i];
      const act = () => {
        if (it.agg) { browse(d.path); return; }                 /* 「其余」＝入口：打开这一层清单 */
        if (it.dir) { tmZoom(g, it, () => tmDraw(it.path)); return; }  /* 文件夹：放大镜推进再换内容 */
        browse(d.path);                                          /* 文件：看它所在目录的清单（删除按钮都在那儿） */
      };
      g.onclick = act;
      g.onkeydown = (ev) => { if (ev.key === "Enter" || ev.key === " ") { ev.preventDefault(); act(); } };
      const hotOn = (ev) => { svg.classList.add("tm-hot"); g.classList.add("hot"); tmTip(ev, it); };
      const hotOff = () => {
        g.classList.remove("hot");
        svg.classList.remove("tm-hot");
        tmHideTip();
      };
      g.onmouseenter = g.onmousemove = hotOn;
      g.onmouseleave = g.onblur = hotOff;
      g.onfocus = () => { const b = g.getBoundingClientRect(); hotOn({ clientX: b.left + b.width / 2, clientY: b.top + 4 }); };
    });
  }
  setBadge("treemap", human(d.total || 0));

  const badge = document.querySelector('[data-field="tmcount"]');
  if (badge) {
    badge.textContent = cells.filter((c) => !c.agg).length + " 块" +
      (d.omitted && d.omitted.count ? ` · 其余 ${d.omitted.count} 项并作一块` : "");
  }
  /* 图例只当颜色钥匙用：不把"文件夹"和里面的文件相加（那会重复计数，数字就不诚实了） */
  $("tm-legend").innerHTML =
    `<span class="lg lg-g">可自动清理</span><span class="lg lg-y">需人工判断</span>` +
    `<span class="lg lg-r">谨慎清理</span><span class="lg lg-n">其他文件</span>` +
    `<span class="lg lg-dir">没什么可清的文件夹</span>` +
    `<span class="lg-more">这一层共 ${human(d.total || 0)} · 文件夹的颜色＝里面最主要的档</span>`;

  /* 反向运镜（与 tmZoom 的"放大镜推进"成对）：下钻是镜头推进，回上层就该是镜头拉出——
   * 新内容先摆到放大 1.5 倍的起始帧，强排一次让起始态生效，再摘类让它过渡回原位。
   * transition 只在基态声明：加 tm-back 时 transition:none 直接就位，摘掉时才走过渡。 */
  if (opt && opt.back && !REDUCED) {
    svg.classList.add("tm-back");
    void svg.getBoundingClientRect();
    svg.classList.remove("tm-back");
  }
}

