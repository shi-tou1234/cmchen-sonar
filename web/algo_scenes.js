/* algo_scenes.js —— 算法演示的四个场景（数据帧 + 持久 DOM 渲染 + 讲解文字）。
 *
 * 设计抄自 CampusGraph 的三区工作台：算法状态 = 完整帧序列，render 只负责把
 * 第 i 帧画进持久 DOM——节点挪位、方块生长、卡片在泳道间位移都靠 CSS
 * transition"动"出来，不是换文字。每个场景 = { no, name, blurb, src, about, frames(), mount(stage, side) }，
 * mount 返回 { goto(i) }。
 *
 * 2026-10-06 重排的两条硬规矩（旧版就是踩了这两条，演示画得"一头雾水"）：
 *   ① 舞台里的东西一律走常规流（flex / grid 排布），不再用写死的 px 坐标。
 *      旧版把数字卡按 translate(px,px) 摆到写死的位置，舞台一窄就全错位、还被
 *      overflow:hidden 裁掉半截；卡片挂在第①条泳道里再 translate 出去，等于自己裁自己。
 *   ② 需要"飞过去"的动作（数字卡进堆、文件卡换幕）用 FLIP：先量旧位置，
 *      搬完再量新位置，用一段反向 transform 把位移差补回来，再让它过渡回 0。
 *      量到的尺寸是 0（浮层还没显示）就直接落位、不做动画。
 * 诚实口径：帧是真算法在本文件里跑出来的，但数据是玩具——真实扫描/布局在 C 内核。
 * Node 下（无 document）只导出帧生成器，供 smoke_js 跑判据。
 */
(function (root) {
  "use strict";

  function fmtBytes(n) {
    if (n >= 1e9) return (n / 1e9).toFixed(1) + " GB";
    if (n >= 1e6) return (n / 1e6).toFixed(0) + " MB";
    if (n >= 1e3) return (n / 1e3).toFixed(0) + " KB";
    return n + " B";
  }
  function el(tag, cls, text) {
    var e = document.createElement(tag);
    if (cls) e.className = cls;
    if (text != null) e.textContent = text;
    return e;
  }

  /* FLIP：moves = [{ el, to }]，to 负责把元素搬到新位置（改父节点/改顺序都行）。
   * 一趟里先把所有旧位置量完再统一搬——否则先搬的会污染后量的。 */
  function flip(moves) {
    var before = moves.map(function (m) { return m.el.getBoundingClientRect(); });
    moves.forEach(function (m) { m.to(); });
    var after = moves.map(function (m) { return m.el.getBoundingClientRect(); });
    moves.forEach(function (m, i) {
      var b = before[i], a = after[i];
      if (!b.width || !b.height) return;            /* 浮层还没显示，量到 0：直接落位 */
      var dx = b.left - a.left, dy = b.top - a.top;
      if (!dx && !dy) return;
      var s = m.el.style;
      s.transition = "none";
      s.transform = "translate(" + dx + "px," + dy + "px)";
      void m.el.offsetWidth;                        /* 强制回流：让"搬过去"这一帧先落定 */
      s.transition = "";
      s.transform = "";
    });
  }

  /* ================= 场景一：扫描器 · 显式栈 ================= */
  /* 玩具目录树（坐标手排；junction 照内核口径"标截断、不进入"）。
   * 画布 760×470：节点 150×34、字号 13，缩到 ~700px 宽的舞台仍读得清；
   * 名字与大小分两行，免得长文件名互相压叠。 */
  var SCAN_TREE = [
    { id: "root", name: "D:\\", x: 305, y: 6, parent: "" },
    { id: "users", name: "Users", x: 10, y: 124, parent: "root", dir: true },
    { id: "appdata", name: "AppData", x: 200, y: 124, parent: "root", dir: true },
    { id: "junc", name: "@旧备份", x: 390, y: 124, parent: "root", junction: true },
    { id: "pagefile", name: "pagefile.sys", x: 560, y: 124, parent: "root", size: 4e9 },
    { id: "video", name: "视频", x: 0, y: 242, parent: "users", dir: true },
    { id: "desktop", name: "桌面", x: 180, y: 242, parent: "users", dir: true },
    { id: "temp", name: "Temp", x: 380, y: 242, parent: "appdata", dir: true },
    { id: "f1", name: "假期.mp4", x: 0, y: 360, parent: "video", size: 2.4e9 },
    { id: "f2", name: "会议录屏.mp4", x: 155, y: 360, parent: "video", size: 8e8 },
    { id: "f3", name: "报表.xlsx", x: 350, y: 360, parent: "desktop", size: 12e6 },
    { id: "f4", name: "tmp1.bin", x: 520, y: 360, parent: "temp", size: 3e8 }
  ];
  var SCAN_KIDS = {
    root: ["users", "appdata", "junc", "pagefile"],
    users: ["video", "desktop"], appdata: ["temp"],
    video: ["f1", "f2"], desktop: ["f3"], temp: ["f4"]
  };
  var NODE_W = 150, NODE_H = 34;
  function scanMeta(id) {
    for (var i = 0; i < SCAN_TREE.length; i++) if (SCAN_TREE[i].id === id) return SCAN_TREE[i];
    return null;
  }

  function scanFrames() {
    var frames = [], stack = [], files = 0, dirs = 0, trunc = 0, bytes = 0;
    var visited = {}, trunced = {}, cursor = {};
    function snap(cap, action) {
      frames.push({ cap: cap, action: action, stack: stack.slice(), files: files, dirs: dirs,
                    trunc: trunc, bytes: bytes, visited: Object.keys(visited),
                    trunced: Object.keys(trunced), cur: stack.length ? stack[stack.length - 1] : "" });
    }
    stack.push("root"); visited.root = 1;
    snap("起点：根目录压进显式栈。不递归——递归会把深目录的函数调用栈撑爆。", "push(D:\\)");
    while (stack.length) {
      var cur = stack[stack.length - 1];
      var kids = SCAN_KIDS[cur] || [];
      var i = cursor[cur] || 0;
      if (i >= kids.length) {
        stack.pop();
        snap("「" + cur + "」的条目枚举完：出栈，控制权交还主循环（每帧干满 40ms 就收手，界面始终能刷新）。", "pop(" + cur + ")");
        continue;
      }
      cursor[cur] = i + 1;
      var meta = scanMeta(kids[i]);
      if (meta.junction) {
        trunc++; trunced[meta.id] = 1;
        snap("看到联接（junction）：只记一笔 truncated，绝不进去——防止顺着链接绕圈，也防止删到别处。", "截断 " + meta.name);
      } else if (meta.dir) {
        dirs++; visited[meta.id] = 1;
        stack.push(meta.id);
        snap("目录「" + meta.name + "」进栈：先记下、待会儿再枚举（深度优先全靠这个栈）。", "push(" + meta.name + ")");
      } else {
        files++; bytes += meta.size || 0; visited[meta.id] = 1;
        snap("文件「" + meta.name + "」（" + fmtBytes(meta.size) + "）：大小累计到所有祖先节点上。", "文件 " + meta.name);
      }
    }
    snap("扫完：文件 " + files + " 个、目录 " + dirs + " 个、联接截断 " + trunc + " 个、合计 " + fmtBytes(bytes) +
         "。真实扫描器（scan.c）就是这套动作，只是每帧干 40ms 就交还界面。", "完成");
    return frames;
  }

  function scanMount(stage, side) {
    var NS = "http://www.w3.org/2000/svg";
    var svg = document.createElementNS(NS, "svg");
    svg.setAttribute("viewBox", "0 0 760 412");
    svg.setAttribute("class", "ad-svg");
    stage.appendChild(svg);
    var nodes = {}, edges = {};
    SCAN_TREE.forEach(function (n) {
      if (n.parent) {
        var p = scanMeta(n.parent);
        var ln = document.createElementNS(NS, "line");
        ln.setAttribute("x1", p.x + NODE_W / 2); ln.setAttribute("y1", p.y + NODE_H);
        ln.setAttribute("x2", n.x + NODE_W / 2); ln.setAttribute("y2", n.y);
        ln.setAttribute("class", "ad-edge");
        svg.appendChild(ln);
        edges[n.id] = ln;
      }
      var g = document.createElementNS(NS, "g");
      g.setAttribute("transform", "translate(" + n.x + "," + n.y + ")");
      var r = document.createElementNS(NS, "rect");
      r.setAttribute("width", NODE_W); r.setAttribute("height", NODE_H); r.setAttribute("rx", 8);
      r.setAttribute("class", "ad-node" + (n.junction ? " junc" : "") + (n.dir ? " dir" : ""));
      g.appendChild(r);
      var t = document.createElementNS(NS, "text");
      t.setAttribute("x", NODE_W / 2); t.setAttribute("y", n.size ? 15 : 21);
      t.setAttribute("text-anchor", "middle");
      t.setAttribute("class", "ad-node-tx");
      t.textContent = n.name;
      g.appendChild(t);
      if (n.size) {
        var s = document.createElementNS(NS, "text");
        s.setAttribute("x", NODE_W / 2); s.setAttribute("y", 29);
        s.setAttribute("text-anchor", "middle");
        s.setAttribute("class", "ad-node-sub");
        s.textContent = fmtBytes(n.size);
        g.appendChild(s);
      }
      svg.appendChild(g);
      nodes[n.id] = g;
    });
    var stackBox = el("div", "ad-vstack");
    side.appendChild(stackBox);
    var counts = el("div", "ad-kv");
    side.appendChild(counts);
    return {
      goto: function (frame) {
        SCAN_TREE.forEach(function (n) {
          var g = nodes[n.id];
          var cls = "ad-node" + (n.junction ? " junc" : "") + (n.dir ? " dir" : "");
          if (frame.trunced[n.id]) cls += " cut";
          else if (frame.visited[n.id]) cls += " seen";
          if (frame.cur === n.id) cls += " cur";
          g.firstChild.setAttribute("class", cls);
          g.setAttribute("opacity", frame.visited[n.id] || frame.cur === n.id ? 1 : 0.4);
          if (edges[n.id]) edges[n.id].setAttribute("class", "ad-edge" + (frame.visited[n.id] ? " lit" : ""));
        });
        stackBox.textContent = "";
        stackBox.appendChild(el("b", null, "显式栈（顶在上）"));
        for (var k = frame.stack.length - 1; k >= 0; k--) {
          stackBox.appendChild(el("div", "ad-chip stack" + (k === frame.stack.length - 1 ? " top" : ""),
                                  scanMeta(frame.stack[k]).name));
        }
        if (!frame.stack.length) stackBox.appendChild(el("span", "ad-muted", "（空）"));
        counts.innerHTML = "文件 <b>" + frame.files + "</b> · 目录 <b>" + frame.dirs +
          "</b> · 截断 <b>" + frame.trunc + "</b> · 已累计 <b>" + fmtBytes(frame.bytes) + "</b>";
      }
    };
  }

  /* ================= 场景二：Top-K · 定长小顶堆 ================= */
  /* 堆在内存里就是一个数组，所以这里就画成数组：[0] 是堆顶＝准入门槛。
   * 旧版画成一棵"槽位树 + 写死坐标的数字卡"，舞台一窄就全部错位、下半截被裁掉，
   * 读者根本看不出哪个数在堆里、哪个在等——同一个道理，数组反而更诚实。 */
  var TOPK_K = 3;
  var TOPK_SEQ = [32, 15, 40, 8, 22, 51];

  function topkFrames() {
    var frames = [], heap = [], evicted = [], read = 0, dropped = [];
    function swap(i, j) { var t = heap[i]; heap[i] = heap[j]; heap[j] = t; }
    function siftDown(i, n) {
      for (;;) {
        var m = i, l = 2 * i + 1, r = 2 * i + 2;
        if (l < n && heap[l] < heap[m]) m = l;
        if (r < n && heap[r] < heap[m]) m = r;
        if (m === i) return;
        swap(i, m);
        frames.push({ heap: heap.slice(), hl: [i, m], evicted: evicted.slice(), read: read,
                      dropped: dropped.slice(), cap: "下沉：与更小的子节点交换，把堆顶重新养成最小值。" });
        i = m;
      }
    }
    function snap(cap, hl) {
      frames.push({ heap: heap.slice(), hl: hl || [], evicted: evicted.slice(), read: read,
                    dropped: dropped.slice(), cap: cap });
    }
    snap("从 " + TOPK_SEQ.length + " 个数里只留最大的 " + TOPK_K + " 个：用定长小顶堆——堆顶永远是当前 K 个里最小的，它是准入门槛。");
    TOPK_SEQ.forEach(function (v) {
      read++;
      if (heap.length < TOPK_K) {
        heap.push(v);
        var i = heap.length - 1;
        while (i > 0) {
          var p = (i - 1) >> 1;
          if (heap[i] < heap[p]) { swap(i, p); snap("新数 " + v + " 入堆后上浮：与父节点交换。", [i, p]); i = p; }
          else break;
        }
        snap("新数 " + v + " 入堆（堆未满，直接收）。", [heap.indexOf(v)]);
      } else if (v > heap[0]) {
        var old = heap[0];
        evicted.push(old);
        heap[0] = v;
        snap("新数 " + v + " 比堆顶 " + old + " 大：踢掉堆顶换上新数，然后下沉。", [0]);
        siftDown(0, heap.length);
      } else {
        dropped.push(v);
        snap("新数 " + v + " 不大于堆顶 " + heap[0] + "：连入堆资格都没有，直接丢。", []);
      }
    });
    snap("跑完：留下的就是 Top-" + TOPK_K + " = " + heap.slice().sort(function (a, b) { return b - a; }).join("、") +
         "。全程只有 K 个位置，内存 O(K)——百万文件也只占这么点。真实排序在 topk.c 的 tk_sorted 里。");
    return frames;
  }

  function topkMount(stage, side) {
    var cells = [], waitCells = {}, tiles = {}, evictRow;

    var line = el("div", "ad-tk-line");
    line.appendChild(el("span", "ad-tk-hint", "堆数组（内存里就是这一个数组：下标 i 的子节点是 2i+1 / 2i+2）"));
    var gate = el("span", "ad-gate", "▲ [0] 就是门槛：比它小的数进不来");
    line.appendChild(gate);
    stage.appendChild(line);

    var arr = el("div", "ad-tk-arr");
    for (var i = 0; i < TOPK_K; i++) {
      var c = el("div", "ad-cell" + (i === 0 ? " head" : ""));
      var tag = el("b", "ad-cell-tag", "[" + i + "]" + (i === 0 ? " 堆顶" : ""));
      c.appendChild(tag);
      var box = el("div", "ad-cell-box");
      c.appendChild(box);
      cells.push(box);
      arr.appendChild(c);
    }
    stage.appendChild(arr);

    stage.appendChild(el("div", "ad-sub", "本轮读到的数（从左往右一个一个来）"));
    var stream = el("div", "ad-tk-stream");
    TOPK_SEQ.forEach(function (v, k) {
      var c = el("div", "ad-cell dim");
      c.appendChild(el("b", "ad-cell-tag", String(k + 1)));
      var box = el("div", "ad-cell-box");
      c.appendChild(box);
      stream.appendChild(c);
      waitCells[v] = box;
      var t = el("div", "ad-tok wait", String(v));
      box.appendChild(t);
      tiles[v] = t;
    });
    stage.appendChild(stream);

    var evWrap = el("div", "ad-tk-ev");
    evWrap.appendChild(el("b", "ad-sub2", "淘汰区（比门槛小的 / 被顶替下来的）"));
    evictRow = el("div", "ad-tk-evrow");
    evWrap.appendChild(evictRow);
    stage.appendChild(evWrap);

    var verdict = el("div", "ad-kv");
    side.appendChild(verdict);
    var meter = el("div", "ad-kv");
    side.appendChild(meter);

    return {
      goto: function (frame) {
        var moves = [];
        TOPK_SEQ.forEach(function (v) {
          var t = tiles[v];
          var at = frame.heap.indexOf(v);
          var inEv = frame.evicted.indexOf(v);
          var inDrop = frame.dropped.indexOf(v);
          var into = waitCells[v];
          if (at >= 0) into = cells[at];
          else if (inEv >= 0 || inDrop >= 0) into = evictRow;
          if (t.parentNode !== into) moves.push({ el: t, to: function (box, node) {
            return function () { box.appendChild(node); };
          }(into, t) });
          var cls = "ad-tok";
          if (at >= 0) cls += (at === 0 ? " in top" : " in") + (frame.hl.indexOf(at) >= 0 ? " hl" : "");
          else if (inEv >= 0) cls += " out";
          else if (inDrop >= 0) cls += " drop";
          else cls += " wait";
          if (t.className !== cls) t.className = cls;
        });
        flip(moves);
        /* 本轮判定 + 计数：舞台上没有的信息才放这儿，不重复堆数组。
         * 判定行按"这个数最终去了哪"说话——堆顶是下沉完的终态，拿它比大小会把
         * "51 顶替进堆"说成"不比门槛大直接丢"（文字与动画打架，实测抓到过）。 */
        var cur = frame.read ? TOPK_SEQ[frame.read - 1] : null;
        var where = "";
        if (frame.read) {
          if (frame.heap.indexOf(cur) >= 0 && frame.heap.length < TOPK_K) where = "<br>堆还没满，先收进来";
          else if (frame.heap.indexOf(cur) >= 0) {
            var oldTop = frame.evicted.length ? frame.evicted[frame.evicted.length - 1] : null;
            where = "<br>比门槛大 → 顶替" + (oldTop != null && oldTop !== cur ? "（原门槛 " + oldTop + "）" : "") + " + 下沉";
          }
          else if (frame.dropped.indexOf(cur) >= 0) where = "<br>不比门槛大 → 直接丢";
          else where = "<br>正在调整堆……";
        }
        verdict.innerHTML = frame.read
          ? "<b>第 " + frame.read + " 个数　" + cur + "</b><br>门槛（堆顶）= " + frame.heap[0] + where
          : "<b>还没开始读数</b>";
        meter.innerHTML = "已读 <b>" + frame.read + " / " + TOPK_SEQ.length +
          "</b> · 在堆 <b>" + frame.heap.length + "</b> · 淘汰 <b>" +
          (frame.evicted.length + frame.dropped.length) + "</b> 个";
      }
    };
  }

  /* ================= 场景三：空间地图 · squarified ================= */
  var TM_ITEMS = [
    { n: "视频", v: 24 }, { n: "游戏", v: 19 }, { n: "系统", v: 14 },
    { n: "照片", v: 9 }, { n: "文档", v: 6 }, { n: "其他", v: 4 }
  ];
  function worstRatio(areas, side) {
    if (!areas.length || side <= 0) return 1;
    var sum = 0;
    areas.forEach(function (a) { sum += a; });
    var s2 = side * side, sh2 = sum * sum, worst = 0;
    areas.forEach(function (a) {
      if (a <= 0) return;
      var v = Math.max(s2 * a / sh2, sh2 / (s2 * a));
      if (v > worst) worst = v;
    });
    return worst;
  }
  function tmFrames() {
    var W = 900, H = 480, total = 0;
    TM_ITEMS.forEach(function (it) { total += it.v; });
    var items = TM_ITEMS.map(function (it) { return { n: it.n, area: it.v / total * W * H, v: it.v }; });
    var frames = [], acc = [], rowsAcc = [];
    var x = 0, y = 0, w = W, h = H, i = 0, rowNo = 0;
    frames.push({ rects: [], rows: [], cap: "把 6 块面积（面积＝占用）铺进 " + W + "×" + H +
      " 的画布：按面积从大到小、一行一行贪心地试。块尽量接近正方形——长条难看清也难点。" });
    while (i < items.length) {
      var horiz = w < h, side = horiz ? w : h;
      var row = [];
      while (i + row.length < items.length) {
        var cand = items[i + row.length].area;
        var curWorst = row.length ? worstRatio(row, side) : Infinity;
        var nextWorst = worstRatio(row.concat([cand]), side);
        if (row.length && nextWorst > curWorst) break;
        row.push(cand);
      }
      var rowA = 0;
      row.forEach(function (a) { rowA += a; });
      var isLast = i + row.length >= items.length;
      var t = isLast ? (horiz ? h : w) : Math.max(1, Math.round(rowA / side));
      var px = horiz ? x : y, span = horiz ? w : h, pu = 0;
      row.forEach(function (a, j) {
        var cl = j === row.length - 1 ? span - pu : Math.round(a / t);
        if (cl < 0) cl = 0;
        var r = horiz ? { x: x, y: y, w: horiz ? cl : t, h: horiz ? t : cl } : { x: x, y: px, w: t, h: cl };
        r.n = items[i + j].n; r.v = items[i + j].v;
        if (horiz) { r.w = cl; r.h = t; } else { r.x = x; r.y = px; r.w = t; r.h = cl; }
        acc.push(r);
        px += cl; pu += cl;
      });
      rowNo++;
      var ratio = worstRatio(row, side).toFixed(2);
      rowsAcc.push({ k: rowNo, blocks: row.length, ratio: ratio, side: horiz ? "横" : "竖" });
      frames.push({
        rects: acc.slice(), rows: rowsAcc.slice(),
        cap: "第 " + rowNo + " 行（" + (horiz ? "横" : "竖") + "铺）：" + row.length +
             " 块，最差长宽比 " + ratio + "——再加入下一块会更差，立刻收行。这就是 squarified 的贪心。"
      });
      if (horiz) { y += t; h -= t; } else { x += t; w -= t; }
      i += row.length;
    }
    frames.push({ rects: acc.slice(), rows: rowsAcc.slice(),
                  cap: "铺完：面积严格正比于占用、末格吃剩余整数铺满一块不多。真实布局在 C 侧（treemap.c）算好，浏览器只负责画。" });
    return frames;
  }
  function tmMount(stage, side) {
    var NS = "http://www.w3.org/2000/svg";
    var svg = document.createElementNS(NS, "svg");
    svg.setAttribute("viewBox", "0 0 900 480");
    svg.setAttribute("class", "ad-svg");
    stage.appendChild(svg);
    var palette = ["#8a6418", "#b06a3a", "#5b7f4e", "#7a6a9a", "#4e7f8f", "#9a8a5a"];
    var made = [];
    var table = el("div", "ad-kv");
    side.appendChild(table);
    return {
      goto: function (frame) {
        frame.rects.forEach(function (r, i) {
          if (!made[i]) {
            var rc = document.createElementNS(NS, "rect");
            rc.setAttribute("rx", 6);
            rc.setAttribute("class", "ad-rect");
            rc.setAttribute("fill", palette[i % palette.length]);
            svg.appendChild(rc);
            var tx = document.createElementNS(NS, "text");
            tx.setAttribute("class", "ad-tm-tx");
            svg.appendChild(tx);
            made[i] = { rc: rc, tx: tx };
          }
          var o = made[i];
          o.rc.setAttribute("x", r.x + 2); o.rc.setAttribute("y", r.y + 2);
          o.rc.setAttribute("width", Math.max(r.w - 4, 0)); o.rc.setAttribute("height", Math.max(r.h - 4, 0));
          o.tx.setAttribute("x", r.x + 10); o.tx.setAttribute("y", r.y + 22);
          o.tx.setAttribute("opacity", r.w > 70 ? 1 : 0);
          o.tx.textContent = r.n + " " + r.v;
        });
        while (made.length > frame.rects.length) {
          var o = made.pop();
          svg.removeChild(o.tx); svg.removeChild(o.rc);
        }
        table.textContent = "";
        table.appendChild(el("b", null, "行决策（贪心收行）"));
        (frame.rows || []).forEach(function (r) {
          table.appendChild(el("div", "ad-chip stack",
            "行" + r.k + "（" + r.side + "铺）· " + r.blocks + " 块 · 最差比 " + r.ratio));
        });
      }
    };
  }

  /* ================= 场景四：找重复 · 三幕流水线 ================= */
  var DUP_FILES = [
    { n: "A1.iso", s: "4.0G" }, { n: "A2.iso", s: "4.0G" }, { n: "A3.iso", s: "4.0G" },
    { n: "B1.zip", s: "700M" }, { n: "B2.zip", s: "700M" },
    { n: "C1.tmp", s: "4K" }, { n: "C2.tmp", s: "4K" }, { n: "D1.bin", s: "9M" }
  ];
  /* 每一幕的卡片状态：lane(0..2) / out(出局) / keep(建议保留) / drop(多余副本)。
   * 手排教学数据：A3 抽样就不同（只错杀不放过）、D1 大小独一无二（分桶即出局）。 */
  function dupCards(stage) {
    return DUP_FILES.map(function (f) {
      var lane = 0, out = false, keep = false, drop = false;
      if (f.s === "9M") out = true;                                   /* D1：大小唯一，分桶出局 */
      if (stage >= 1 && !out) lane = 1;                               /* 初筛：进第二列 */
      if (stage >= 2 && f.n === "A3.iso") out = true;                 /* 抽样不同：出局 */
      if (stage >= 3 && !out) lane = 2;                               /* 幸存者进全量校验 */
      if (stage >= 4 && !out) {
        if (f.n === "A1.iso" || f.n === "B1.zip" || f.n === "C1.tmp") keep = true;
        else drop = true;                                             /* 组内多余副本 */
      }
      return { n: f.n, s: f.s, lane: lane, out: out, keep: keep, drop: drop };
    });
  }
  function dupFrames() {
    var caps = [
      "8 个文件先按大小分桶：大小独一无二的（D1.bin · 9M）直接出局——连打开都不用。",
      "第一幕·初筛：只读每份头尾各 4KB 算抽样哈希（打开是延迟活，4 线程并行）。≤8KB 的小文件（C 组）这一读就是全文，当场定案。",
      "抽样分组：A1/A2 的头尾一样，进校验；A3 的头尾就不同——当场出局（抽样便宜，且只错杀不放过）。",
      "第二幕·校验：对幸存候选读全量内容算哈希——不读完没法判等，这幕最吃盘。两幕并行读盘，分组与硬链接判定仍单线程顺序做。",
      "成组：A1+A2（省 4.0G）、B1+B2（省 700M）、C1+C2（省 4K）。组内建议保留第一份，其余可一键只留一份——被占用的自动跳过。"
    ];
    return caps.map(function (cap, stage) {
      return { stage: stage, cap: cap, cards: dupCards(stage) };
    });
  }
  function dupMount(stage, side) {
    var lanesBox = el("div", "ad-lanes3");
    var bodies = [];
    ["① 大小分桶", "② 抽样（头尾 4KB）", "③ 全量校验"].forEach(function (h, k) {
      var l = el("div", "ad-lane3");
      l.appendChild(el("b", null, h + (k === 0 ? " · 零 I/O" : k === 1 ? " · 只读 8KB" : " · 读全文")));
      var body = el("div", "ad-lane-body");
      l.appendChild(body);
      bodies.push(body);
      lanesBox.appendChild(l);
    });
    stage.appendChild(lanesBox);
    var cards = {};
    var meter = el("div", "ad-kv");
    side.appendChild(meter);
    return {
      goto: function (frame) {
        var moves = [];
        DUP_FILES.forEach(function (f) {
          var c = frame.cards.filter(function (q) { return q.n === f.n; })[0];
          var o = cards[f.n];
          if (!o) { o = el("div", "ad-card", f.n + " · " + f.s); cards[f.n] = o; }
          /* 卡片直接住进它那一幕的泳道（常规流），换幕时搬到另一条泳道去——
           * 旧版把卡片全挂在第①条泳道里再 translate 出门，泳道 overflow:hidden 当场把它裁掉。 */
          if (o.parentNode !== bodies[c.lane]) {
            moves.push({ el: o, to: function (box, node) {
              return function () { box.appendChild(node); };
            }(bodies[c.lane], o) });
          }
          var cls = "ad-card";
          if (c.out) cls += " out";
          if (c.keep) cls += " keep";
          if (c.drop) cls += " drop";
          if (o.className !== cls) o.className = cls;
        });
        flip(moves);
        for (var k = 0; k < 3; k++) {
          /* 幕序：k+1 这一幕"正在干"；比它小的都干完了 */
          var st = frame.stage === k ? " active" : frame.stage > k ? " done" : "";
          var want = "ad-lane3" + st;
          if (lanesBox.children[k].className !== want) lanesBox.children[k].className = want;
        }
        var alive = frame.cards.filter(function (c) { return !c.out; }).length;
        var groups = frame.stage >= 4 ? 3 : 0;
        meter.innerHTML = "候选 <b>" + (frame.stage >= 1 ? 7 : 8) + "</b> · 幸存 <b>" + alive +
          "</b> · 成组 <b>" + groups + "</b> 组 · 可省约 <b>4.7 GB</b>";
      }
    };
  }

  /* ================= 小节清单（顺序 = 页面顺序 = 锚点顺序） ================= */
  /* about：常驻讲解。挂在场景定义里，和帧生成器同源，改算法时讲解跟着改。 */
  var API = {
    scan: {
      no: "①", name: "扫描器 · 显式栈", src: "src/scan.c · 每帧 ≤40ms",
      blurb: "深度优先全靠显式栈：目录进栈、文件记账、联接截断，每帧 40ms 交还界面。",
      about: {
        lead: "把选中的盘整棵树走一遍，边走边把每个文件的大小加到它的每一级父目录上——总览里的“占了多少”就是这儿来的。",
        facts: [
          ["为什么不用递归", "目录能套很深，递归会把函数调用栈撑爆；而且递归没法“干 40ms 就撒手”。改成自己维护一个栈，深度只吃堆内存，还能随时暂停、让界面刷新。"],
          ["代价", "时间 O(节点数)（每个目录进栈、出栈各一次）；额外内存 O(树深)。"],
          ["两条不变量", "① 联接（junction）只记一笔 truncated、绝不进去——既不绕圈，也不会删到别处；② 每个文件的大小都会累加到它的所有祖先上（所以父目录的数是算出来的，不是存出来的）。"]
        ],
        watch: "右侧那摞就是个真栈：刚进栈的目录在最上面。舞台上绿框是当前正在枚举的目录，红框是联接（被截断、不进入），灰掉的是还没走到的。"
      },
      frames: scanFrames, mount: scanMount
    },
    topk: {
      no: "②", name: "Top-K · 定长小顶堆", src: "src/topk.c",
      blurb: "定长小顶堆：堆顶是准入门槛，百万文件也只留 K 个位置（O(K) 内存）。",
      about: {
        lead: "从几十万个文件里挑出最大的 20 个，用来出“最占地方的排行”。",
        facts: [
          ["为什么不先排序", "全排序要 O(n log n) 时间 + 存下所有项 O(n) 内存；百万文件内存吃不消。只留 K 个位置就够了。"],
          ["代价", "时间 O(n log K)（≈线性）；内存 O(K)＝只占 20 条记录。"],
          ["两条不变量", "① 堆顶永远是当前 K 个里最小的那个，所以它是“准入门槛”；② 堆里装的始终是“目前为止最大的 K 个”——被踢出去的数比此刻的 K 个都小，再也回不来。"]
        ],
        watch: "堆在内存里就是个数组，所以舞台里画的就是数组本身：[0] 是堆顶，也就是门槛。新数比门槛大就顶替它、再“下沉”把堆顶养回最小值；比门槛小连进堆资格都没有，直接掉进淘汰区。"
      },
      frames: topkFrames, mount: topkMount
    },
    tm: {
      no: "③", name: "空间地图 · squarified", src: "src/treemap.c · web/panel_tm.js",
      blurb: "按面积从大到小贪心分行，块尽量接近正方形，整数精确铺满。",
      about: {
        lead: "把每个文件夹的占用画成方块——面积严格正比于占用字节数，一眼看出谁最占地方。",
        facts: [
          ["为什么不直接切条", "按行硬切会切出又长又窄的条，面积再大也看不出差别（人眼对长宽比很敏感）。squarified 让每块尽量接近正方形。"],
          ["代价", "时间 O(n)：每加一块算一次“最差长宽比”，变差就立刻收行换方向；整数精确铺满——取整的零头全给每行/每列的最后一格，拼起来恰好铺满父矩形，一块不多一块不少。"],
          ["两条不变量", "① 面积正比于字节数（为零的项按 1 兜底，免得画出看不见的块）；② 铺满不重叠，末格吃剩余。"]
        ],
        watch: "右侧“行决策”每收一行记一笔：几块、最差长宽比多少。看到比值可能要变差就收行——这就是整个贪心。真实坐标是 C 侧（treemap.c）算好给前端的。"
      },
      frames: tmFrames, mount: tmMount
    },
    dup: {
      no: "④", name: "找重复 · 三幕流水线", src: "src/dedup.c",
      blurb: "大小分桶 → 头尾 4KB 抽样 → 全量校验；两幕并行读盘，抽样只错杀不放过。",
      about: {
        lead: "找出内容完全相同的文件（同一份存了几遍），只留一份。",
        facts: [
          ["为什么不直接两两比", "那要 O(n²) 次全量读盘，盘直接躺平。三级漏斗把绝大多数文件在“不用读”或“只读一点点”时就排除掉。"],
          ["代价", "① 大小分桶零 I/O，通常 99% 在这一级出局；② 头尾各 4KB 抽样；③ 只有幸存者才读全文算哈希。两幕并行读盘（打开文件是延迟活），但分组与硬链接判定仍单线程顺序做——与串行版逐组对拍一致。"],
          ["两条不变量", "① 抽样只“错杀”不“放过”——头尾不同就能断定内容不同，头尾相同才进下一幕；② ≤8KB 的小文件在第二幕那一读就是全文，当场定案。"]
        ],
        watch: "三条泳道就是三幕，文件卡从第①条一路往右走：灰掉划掉＝出局，绿色＝这一组建议保留的那一份。走不到右边的，都是省下读盘的量。"
      },
      frames: dupFrames, mount: dupMount
    }
  };
  if (typeof module !== "undefined" && module.exports) {
    var exported = {};
    Object.keys(API).forEach(function (k) { exported[k] = API[k].frames; });
    module.exports = exported;
  } else {
    root.AlgoScenes = API;
  }
})(typeof window !== "undefined" ? window : globalThis);
