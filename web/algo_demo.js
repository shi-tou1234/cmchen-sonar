/* algo_demo.js —— 算法演示播放器（**五个栏目**的工作台，2026-10-06 二次重排）。
 *
 * 上一版："一页到底 + 顶部锚点"。两条病根：锚点按钮没有样式（裸 button，被用户
 * 点名"太丑"）；讲解和动画隔着一整屏滚动——看文字时看不到动画，还是"结合不到一起"。
 * 现在：浮层里也用主界面那套「目录 + 栏目」。左侧栏目栏一次亮一栏：「架构总览」是
 * index.html 里的静态条目，四个算法的条目在这里按小节清单生成；点哪栏，右边内容区
 * 就换成哪栏（互斥显示）。每个算法一屏放完——左栏常驻讲解（一句话 / 怎么看 /
 * 原理·代价·不变量），右栏它自己的演示（舞台 / 状态检查器 / 播放条 / 逐帧字幕），
 * 文字与动画同屏。
 *
 * 每节的交互骨架抄自 CampusGraph：算法状态 = 完整帧序列（algo_scenes.js 生成），
 * 播放器把第 i 帧画进**持久 DOM**（CSS transition 负责动画），
 * ◀上一步 / ▶播放 / 单步→ / ↺重置 + 进度条 + 步数 x/y + 速度档；空格与 ←→ 作用于
 * "当前栏目"（栏目栏点亮的那一栏；架构总览没有演示，这时不抢按键）。
 * 诚实口径：帧是真算法模拟，数据是玩具；真实扫描/布局在 C 内核（场景文件头有同样声明）。
 * 清单对账：index.html 的 script 标签、tools/embed_assets.py 的 FILES 表、
 * tools/smoke_js.js 的 UI_SCRIPTS/UI_ONLY——smoke 会替我们对齐。
 */
(function () {
  "use strict";
  if (typeof document === "undefined") return;
  var SCENES = window.AlgoScenes;
  var nav = document.getElementById("algo-tabs");
  var host = document.getElementById("algo-secs");
  var overview = document.getElementById("arch-pane-ov");
  if (!SCENES || !nav || !host || !overview) return;

  var overlay = document.getElementById("arch-overlay");
  var pane = document.getElementById("arch-pane");
  var ORDER = ["scan", "topk", "tm", "dup"];      /* 顺序 = 栏目顺序 */
  /* 栏目栏条目（标题 + 一句话说明）：换算法名时这里和场景定义一起改 */
  var RAIL = {
    scan: { ttl: "扫描器", sub: "显式栈 · 不递归" },
    topk: { ttl: "Top-K", sub: "定长小顶堆 · O(K) 内存" },
    tm: { ttl: "空间地图", sub: "squarified 贪心分行" },
    dup: { ttl: "找重复", sub: "三幕流水线 · 两幕并行" }
  };

  function mk(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }

  /* ---------- 一栏 = 眉标 + （左）常驻讲解 + （右）演示：舞台 / 检查器 / 播放条 / 字幕 ---------- */
  function buildSection(key) {
    var sc = SCENES[key];
    var art = mk("article", "alg");
    art.setAttribute("id", "alg-" + key);

    var head = mk("header", "alg-head");
    head.appendChild(mk("span", "alg-no", sc.no));
    head.appendChild(mk("h4", "alg-title", sc.name));
    head.appendChild(mk("span", "alg-src", sc.src));
    head.appendChild(mk("span", "alg-badge", "真算法模拟 · 玩具数据"));
    art.appendChild(head);

    var grid = mk("div", "alg-grid");

    var notes = mk("div", "alg-notes");
    var a = sc.about;
    notes.appendChild(mk("p", "alg-lead", a.lead));
    var watch = mk("p", "alg-watch");
    watch.appendChild(mk("b", null, "怎么看这段动画　"));
    watch.appendChild(document.createTextNode(a.watch));
    notes.appendChild(watch);
    var facts = mk("div", "alg-facts");
    a.facts.forEach(function (f) {
      var d = mk("div", "alg-fact");
      d.appendChild(mk("b", null, f[0]));
      d.appendChild(mk("span", null, f[1]));
      facts.appendChild(d);
    });
    notes.appendChild(facts);
    grid.appendChild(notes);

    var demo = mk("div", "alg-demo");
    var work = mk("div", "ad-work");
    work.appendChild(mk("div", "ad-stage"));
    work.appendChild(mk("aside", "ad-side"));
    demo.appendChild(work);
    demo.appendChild(mk("div", "ad-ctrl"));
    var line = mk("div", "ad-progressline");
    var prog = mk("div", "ad-progress");
    prog.appendChild(mk("div", "ad-progress-fill"));
    line.appendChild(prog);
    line.appendChild(mk("span", "ad-count", "1 / 1"));
    demo.appendChild(line);
    var cap = mk("div", "ad-cap");
    cap.setAttribute("aria-live", "polite");
    demo.appendChild(cap);
    grid.appendChild(demo);

    art.appendChild(grid);
    host.appendChild(art);
    return art;
  }

  /* ---------- 播放器：一节一个，互不干扰 ---------- */
  function makePlayer(key) {
    var art = buildSection(key);
    var sc = SCENES[key];
    var stage = art.querySelector(".ad-stage");
    var side = art.querySelector(".ad-side");
    var ctrl = art.querySelector(".ad-ctrl");
    var cap = art.querySelector(".ad-cap");
    var fill = art.querySelector(".ad-progress-fill");
    var counter = art.querySelector(".ad-count");

    var btnPrev = mk("button", "ghost-btn mini", "◀ 上一步");
    btnPrev.title = "上一步（← 方向键）";
    var btnPlay = mk("button", "primary-btn mini", "▶ 播放");
    btnPlay.title = "播放或暂停（空格）";
    var btnStep = mk("button", "primary-btn mini", "单步 →");
    btnStep.title = "前进一步（→ 方向键）";
    var btnReset = mk("button", "ghost-btn mini", "↺ 重置");
    btnReset.title = "回到第 1 帧";
    var speed = mk("select", "ad-speed");
    speed.setAttribute("aria-label", "播放速度");
    [["1600", "0.5×"], ["900", "1×"], ["450", "2×"], ["200", "4×"]].forEach(function (o) {
      var op = document.createElement("option");
      op.value = o[0];
      op.textContent = o[1];
      if (o[0] === "900") op.selected = true;
      speed.appendChild(op);
    });
    ctrl.append(btnPrev, btnPlay, btnStep, btnReset, speed);

    var frames = sc.frames();
    var view = sc.mount(stage, side);
    var idx = 0, timer = null;

    function draw() {
      view.goto(frames[idx]);
      cap.textContent = frames[idx].cap;
      counter.textContent = (idx + 1) + " / " + frames.length;
      fill.style.width = ((idx + 1) / frames.length * 100).toFixed(1) + "%";
      btnPrev.disabled = idx <= 0;
      btnStep.disabled = idx >= frames.length - 1;
    }
    function stop() {
      if (timer) { clearInterval(timer); timer = null; }
      btnPlay.textContent = "▶ 播放";
    }
    function start() {
      btnPlay.textContent = "⏸ 暂停";
      timer = setInterval(function () {
        if (idx >= frames.length - 1) { stop(); return; }
        idx++; draw();
      }, parseInt(speed.value, 10));
    }
    function play() {
      if (timer) { stop(); return; }
      if (idx >= frames.length - 1) idx = 0;
      start();
    }
    function step() { stop(); if (idx < frames.length - 1) { idx++; draw(); } }
    function prev() { stop(); if (idx > 0) { idx--; draw(); } }
    function reset() { stop(); idx = 0; draw(); }

    btnPlay.onclick = play;
    btnStep.onclick = step;
    btnPrev.onclick = prev;
    btnReset.onclick = reset;
    speed.onchange = function () { if (timer) { clearInterval(timer); timer = null; start(); } };
    draw();

    return { key: key, el: art, stop: stop, play: play, step: step, prev: prev, reset: reset };
  }

  var players = ORDER.map(makePlayer);

  /* ---------- 栏目栏：四个算法条目（架构总览那条是 index.html 里的静态条目；
     插到快捷键提示前面，提示保持在栏目栏最底下） ---------- */
  var railHint = nav.querySelector(".arch-rail-hint");
  ORDER.forEach(function (k) {
    var r = RAIL[k];
    var b = mk("button", "rail-item");
    b.setAttribute("data-pane", "alg-" + k);
    b.appendChild(mk("span", "no", SCENES[k].no));
    var tx = mk("span", "tx");
    tx.appendChild(mk("span", "ttl", r.ttl));
    tx.appendChild(mk("span", "sub", r.sub));
    b.appendChild(tx);
    nav.insertBefore(b, railHint);
  });

  /* ---------- 栏目切换：互斥显示，点哪栏换哪栏 ---------- */
  var items = Array.prototype.slice.call(nav.querySelectorAll(".rail-item"));
  function showPane(id) {
    overview.classList.toggle("active", id === "arch-pane-ov");
    players.forEach(function (p) {
      var on = id === p.el.id;
      p.el.classList.toggle("active", on);
      if (!on) p.stop();                 /* 换走就停：不在看不见的栏目里空转定时器 */
    });
    items.forEach(function (b) {
      var on = b.getAttribute("data-pane") === id;
      b.classList.toggle("on", on);
      if (on) b.setAttribute("aria-current", "page");
      else b.removeAttribute("aria-current");
    });
    if (pane) pane.scrollTop = 0;        /* 新栏目从头看 */
  }
  items.forEach(function (b) {
    b.onclick = function () { showPane(b.getAttribute("data-pane")); };
  });

  /* ---------- 键盘：空格播放/暂停，←→ 单步（作用于"当前栏目"的演示；
     架构总览栏没有演示，这时不抢按键） ---------- */
  function activePlayer() {
    for (var i = 0; i < players.length; i++) {
      if (players[i].el.classList.contains("active")) return players[i];
    }
    return null;
  }
  document.addEventListener("keydown", function (e) {
    if (!overlay || overlay.classList.contains("hidden")) return;
    var tag = e.target && e.target.tagName;
    if (tag === "INPUT" || tag === "SELECT" || tag === "TEXTAREA") return;
    var p = activePlayer();
    if (!p) return;
    if (e.code === "Space") { e.preventDefault(); p.play(); }
    else if (e.code === "ArrowRight") { e.preventDefault(); p.step(); }
    else if (e.code === "ArrowLeft") { e.preventDefault(); p.prev(); }
  });

  /* 浮层关掉就停掉所有在播的栏目：不留后台定时器 */
  if (overlay && typeof MutationObserver !== "undefined") {
    new MutationObserver(function () {
      if (overlay.classList.contains("hidden")) players.forEach(function (p) { p.stop(); });
    }).observe(overlay, { attributes: true, attributeFilter: ["class"] });
  }
})();
