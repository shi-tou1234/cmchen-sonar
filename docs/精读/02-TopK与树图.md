> 本卷属于《代码精读手册》：**定长小顶堆 Top-K；squarified 矩形树图**。回索引：[../代码精读手册.md](../代码精读手册.md)
> 上一卷：[01-扫描与计划.md](01-扫描与计划.md) ｜ 下一卷：[03-去重.md](03-去重.md)

## 3 · 定长小顶堆：Top-K 排行（`src/topk.c`）

**这个文件负责什么**：`src/topk.c`（66 行）实现一个**容量固定的二叉小顶堆**，在一次全量遍历里挑出"最大的 K 个"文件或目录，并且只占 K 条记录的内存。它不碰文件系统、不分配内存（数组由调用方给），纯粹是一个可以单独编译、单独单测的容器。

**谁在用它**：

- `src/dsight.c:45` `TopK t; tk_init(&t, heap, K);`——CLI 版的 Top-K 收集（`--dump-json` 走这里）
- `src/dsight.c:53` `int acc = tk_push_ex(&t, nd->size, path, &ev);`——灌数据
- `src/dsight.c:59` `int cnt = tk_sorted(&t, sorted, t.n);`——出榜
- `src/webserver.c:1805` `TopK t; tk_init(&t, heap, TOPK);`——网页报告的排行榜，`TOPK` 定义在 `src/webserver.c:39` 为 20
- `src/webserver.c:1816` / `1822`——同上两处调用
- `tests/test_topk.c:73` `tk_init(t, buf, K);`——单测直接对着这个文件编

### 数据结构

结构体本身只有十几行，全在头文件里：

```c
 8  typedef struct { uint64_t size; const char *path; } TKItem;
 9  
10  typedef struct {
11      TKItem *buf;
12      int cap, n;
13  } TopK;
```

（`src/topk.h:8-13`）

- `buf` 是一块**由调用方提供**的连续内存，堆不 malloc、也不拥有它。这里有两个直接后果：第一，`tk_init` 传 `buf=NULL, cap=0` 不会崩，只是"什么都拒"（`tests/test_topk.c:131-134` 就拿这个当 K=0 的用例）；第二，调用方在 `tk_sorted` 返回之后仍然要自己 `free(buf)`，因为堆已经不再引用它了（`src/dsight.c:64`）。
- `cap` 是这块内存能装几个 `TKItem`，`n` 是当前装了几个。`n < cap` 就是"还没满"——这是整个文件里最重要的一次判断，后面每条快路径都从它出发。
- `path` 声明成 `const char *`，但堆**照样接管它的所有权**。这是本项目里一条用注释钉死的约定，写在 `src/topk.h:2`：*"path 所有权约定：插入/替换成功后归堆；替换被挤出的项经 evicted 交还调用方释放。"*（`evicted`＝被挤出去的那一项，本文件里唯一"往外交东西"的出口。）

为什么是 `uint64_t size` 而不是 `size_t`：目录大小会跨 32 位边界，`scan.h:13` 的 `Node.size` 也是 `uint64_t`，保持同构免得中途截断。

### 关键函数逐行

#### `static void swap(TKItem *a, TKItem *b)`（`src/topk.c:5`）

```c
5  static void swap(TKItem *a, TKItem *b) { TKItem t = *a; *a = *b; *b = t; }
```

- **5** 一行写完的三变量交换。注意 `TKItem` 里只有一个 `uint64_t` 和一个指针，编译器完全可以按寄存器交换来做，但源码仍然老老实实开了个临时变量——**不是为了性能，是因为它把"交换"这个动作变成了一个可以被人读懂的东西**。堆排序里到处都要交换，藏一个宏或者内联展开反而更难查。整个文件没有 `#include <stdlib.h>`，因为它压根不需要任何库函数（`string.h` 是给最后那趟稳定插入排序用的）。

#### `static void sift_down(TopK *t, int i)`（`src/topk.c:7-17`）

```c
 7  static void sift_down(TopK *t, int i)
 8  {
 9      for (;;) {
10          int l = 2 * i + 1, r = 2 * i + 2, m = i;
11          if (l < t->n && t->buf[l].size < t->buf[m].size) m = l;
12          if (r < t->n && t->buf[r].size < t->buf[m].size) m = r;
13          if (m == i) return;
14          swap(&t->buf[i], &t->buf[m]);
15          i = m;
16      }
17  }
```

- **7-8** 函数入口。`i` 是"从第几个元素开始往下捋"，**下标而不是指针**——因为后面还要靠下标算孩子下标。
- **9** 死循环外壳。堆的下沉没有"最多几层"的先验知识可写，循环出口只能由**"找不到更小的孩子"**（13 行）来定。写成 `for(;;)` 而不是 `while (i < n/2)`，是因为后者虽然也对（`i` 走到叶子层时 `i >= n/2` 自然成立），但那样就得同时维护"循环变量"和"合法范围"两套判断，一处写漏就死循环。
- **10** 完全二叉树的下标算术：左孩子 `2i+1`、右孩子 `2i+2`。下标从 0 开始，所以是 `2i+1` 而不是课本上 `2i+2`（那是下标从 1 开始的写法）。`m = i` 是哨兵——"目前认为 i 最小"。
- **11-12** 分别和两个孩子比，**严格小于**才换指针。`l < t->n` / `r < t->n` 是越界保护：数组还没填满时，最后几个位置的"孩子"其实落在数组外面。
- **13** `m == i` 说明两个孩子都不比它小，"父不大于子"这条堆性质已经成立，**就地收手**。这一行是整个函数的正确性出口。
- **14-15** 交换并把 `i` 挪到交换后的位置，继续用同一个下标算下一层孩子。**注意交换的是整个 `TKItem`（含指针），不是只换 `size`**——指针必须跟着它的 size 走，否则榜单里会出现"A 文件的大小配 B 文件的路径"。

下沉只做向下，不做向上，**因为它只在一个地方被调用**：新元素刚替换掉堆顶（堆顶是全局最小，换完之后只可能需要往下走）。`tk_push_ex` 里"还没满就入堆"的那条路径走的是手写的上浮循环（31-35 行），没有复用这个函数——这是有意的，两种情况的起点条件不同，混在一个函数里反而要多传参数。

#### `void tk_init(TopK *t, TKItem *buf, int cap)`（`src/topk.c:19-22`）

```c
19  void tk_init(TopK *t, TKItem *buf, int cap)
20  {
21      t->buf = buf; t->cap = cap; t->n = 0;
22  }
```

- **22** `n = 0` 是必须的：调用方传进来的 `TopK` 是栈上未初始化的垃圾（`src/dsight.c:45` 就是 `TopK t;` 直接声明），不把 `n` 清零，第一次 `tk_push_ex` 就会拿垃圾当"当前元素个数"。

`tk_init` 没有任何返回值，因为它没有失败模式：`buf` 是调用方给的，`cap` 是调用方说的。这个函数是纯赋值，永远成功。

#### `int tk_push_ex(TopK *t, uint64_t size, const char *path, TKItem *evicted)`（`src/topk.c:24-45`）

整个文件的核心，三种返回码对应三条路：

```c
24  int tk_push_ex(TopK *t, uint64_t size, const char *path, TKItem *evicted)
25  {
26      if (t->cap <= 0) return 0;
27      if (t->n < t->cap) {
28          t->buf[t->n].size = size; t->buf[t->n].path = path;
29          t->n++;
30          int i = t->n - 1;
31          while (i > 0) {
32              int p = (i - 1) / 2;
33              if (t->buf[i].size < t->buf[p].size) { swap(&t->buf[i], &t->buf[p]); i = p; }
34              else break;
35          }
36          return 1;
37      }
38      if (size > t->buf[0].size) {
39          if (evicted) *evicted = t->buf[0];
40          t->buf[0].size = size; t->buf[0].path = path;
41          sift_down(t, 0);
42          return 2;
43      }
44      return 0;
45  }
```

- **24** 四个参数：堆、候选的字节数、候选的路径、以及一个**出参** `evicted`（可以传 `NULL` 表示"我不关心被挤出去的是谁"）。选出参而不是返回结构体，是因为替换路径上要交出去的只有一个元素，堆里其它 K-1 个元素的指针不该被无谓地拷贝。
- **26** `cap <= 0` 一律拒。K=0 是个真实的边界而不是假想：调用方按配置算出 K 时完全可能算出 0，而 `tests/test_topk.c:132` 明确把"`K=0` 必须返回 0"钉成一条判据。**提前返回而不是让 `t->n < t->cap` 自然失败**，是因为 `cap<0` 时 `0 < 负数` 为假、后半段会走到 `t->buf[0]` 越界读。
- **27** 还没满：直接摊在数组末尾。**这是"小顶堆当门槛"这个思路成立的地方**——满之前根本不比较、也不需要比较，因为还没有门槛可言。
- **28-29** 写入并立刻 `n++`。**先写后加 n**，顺序反了的话 30 行的 `i = t->n - 1` 会指到上一个位置。
- **30-35** 手写的上浮。`i` 从新元素的位置出发，父节点是 `(i-1)/2`（下标从 0 起的除法，和孩子 `2i+1` 是同一套算术的反向）。循环条件 `i > 0` 而不是 `i >= 0`，因为 `i == 0` 时 `(0-1)/2` 在 C 里是 0，会拿自己当自己的父亲然后死循环——**这是 C 的整数除法向零截断带来的真实坑**，不是笔误。同理 33 行的 `else break` 是唯一出口。
- **38** 满了之后的唯一准入条件：`size > t->buf[0].size`，**严格大于**。`buf[0]` 是小顶堆的堆顶，也就是这 K 个里最小的那个，新来的必须严格比它大才值得换。写成 `>=` 会在同大小文件之间反复换手：同大小换进去、再被别人换出来，榜单顺序全靠后面的排序兜底，而指针的所有权交接会多出一堆来回收。`tests/test_topk.c:156` 的 `equal_size_rejected` 就是专门盯这一条。
- **39** 交还所有权。**这是本文件最容易被写错的一行**：新元素马上要占据 `buf[0]`，那么原来 `buf[0]` 那个指针就悬空了，必须在覆盖之前把它交给调用方去 `free`。顺序写成"先覆盖再赋值 evicted"就是一个必现的 use-after-free。判据 `tests/test_topk.c:153` 的 `evicted_pointer_identity` 断言到**指针同一性**（`ev.path == p1`），而不只是"内容相等"。
- **40-41** 就地覆盖堆顶，然后 `sift_down` 把它捋下去。这一步不重新入堆、不做上浮，因为新值比整个堆里除自己以外的所有值都大，它只可能往下走。
- **44** 拒收。**拒收时 `evicted` 一个字节都不写**——这是契约的一部分（`src/topk.h:16`：*"返回 0=被拒(evicted 不写)"*）。调用方据此判断 `path` 的所有权没转移，于是自己 `free`（`src/dsight.c:54`、`src/webserver.c:1817`）。如果这里图省事先把 `*evicted` 清零，语义上没错但会给调用方一个"路径是空指针"的假象，反而容易写错。

**三条返回码合起来构成一套完整的所有权协议**：`1` 和 `2` 之后 `path` 归堆，`0` 之后 `path` 归调用方。`src/dsight.c:53-55` 是它的标准用法：

```c
53          int acc = tk_push_ex(&t, nd->size, path, &ev);
54          if (acc == 0) free(path);
55          else if (acc == 2) free((void *)ev.path);
```

三个分支里没有 `acc == 1`——入堆成功的话指针已经在堆里，**什么都不用做**。而 55 行把旧项释放掉，这就是"被挤出的项按所有权约定交还指针"的兑现处。

`src/webserver.c:1810-1819` 多做了一件事：**先比后建**。

```c
1810                      /* 先比后建：确定能入堆（堆未满或大于堆顶）才构建完整路径，
1811                         免得百万文件每个都 malloc+拼路径再 free */
1812                      if (t.n < t.cap || nd->size > t.buf[0].size) {
1813                          char *path = abs_of_node(s, i);
1814                          if (!path) continue;
1815                          TKItem ev;
1816                          int acc = tk_push_ex(&t, nd->size, path, &ev);
1817                          if (acc == 0) free(path);
1818                          else if (acc == 2) free((void *)ev.path);
1819                      }
```

- **1812** 准入判据**在调用点被复制了一份**。这不是重复劳动而是性能决策：全盘百万文件时，绝大多数文件（绝大多数都比第 20 大的小）根本进不了榜，如果先 `abs_of_node` 拼路径再让堆拒收，就要为 99.9% 的文件付一次 malloc + 字符串拼接 + free 的钱。
- 代价是**判据有两份**。`t.n < t.cap || nd->size > t.buf[0].size` 必须和 `tk_push_ex` 里 26/27/38 行的规则一模一样，否则会漏掉本该入堆的项。`tests/test_topk.c` 的 `stream_matches_reference`（与 O(n·K) 慢速参照逐条对账）只能保证 `topk.c` 自己是对的，**保证不了这个调用点的复制版没走样**——目前它靠 `tools/fixture_check.py` 的 `top_files` 冻结清单（`tests/fixture_data/manifest.json:117-198`）间接兜住。

#### `int tk_sorted(TopK *t, TKItem *out, int outcap)`（`src/topk.c:47-66`）

```c
47  int tk_sorted(TopK *t, TKItem *out, int outcap)
48  {
49      int cnt = t->n < outcap ? t->n : outcap;
50      for (int i = 0; i < cnt; i++) out[i] = t->buf[i];
51      TopK cp; cp.buf = out; cp.cap = cnt; cp.n = cnt;
52      for (int i = cnt / 2 - 1; i >= 0; i--) sift_down(&cp, i);
53      for (int i = cnt - 1; i > 0; i--) { /* 小顶堆逐次弹出最小放尾部 → 数组即降序 */
54          swap(&cp.buf[0], &cp.buf[i]);
55          cp.n = i;
56          sift_down(&cp, 0);
57      }
58      /* 同 size 按 path 升序：稳定插入排序（≤K 个；选择主体是堆） */
59      for (int i = 1; i < cnt; i++) {
60          TKItem key = out[i];
61          int j = i - 1;
62          while (j >= 0 && out[j].size == key.size && strcmp(out[j].path, key.path) > 0) { out[j + 1] = out[j]; j--; }
63          out[j + 1] = key;
64      }
65      return cnt;
66  }
```

- **47-48** 元素个数 `min(n, outcap)`。**这个 `min` 是个陷阱，不是特性**，`src/topk.h:19-21` 专门写了一段警告：小顶堆的 `buf` 只是个无序数组，`buf[0]` 恰好是这 K 个里**最小**的那个，所以 `outcap < n` 时拿到的不是"最大的 outcap 个"，而是"堆数组前 outcap 个排完序"。`outcap=1` 时返回的恰恰是**最小项**，跟"top-1"正好反过来。`tests/test_topk.c:169-177` 用一个 1/2/3/4 的例子把真实行为钉死（期望 `2,1` 而不是 `4,3`），免得下一个调用方误读。**契约是 `outcap >= t->n`**，两个真实调用点都守住了：`src/dsight.c:59` 传 `t.n`，`src/webserver.c:1822` 传 `TOPK`（20，堆容量也是 20）。
- **50** 先把堆数组**拷贝**到 `out`。这一步是"排序不改动堆本身"的全部秘密：**堆排不在原数组上做，先搬到一份副本上，副本被当成新堆**。`tests/test_topk.c:197-201` 用 `memcmp` 字节级比对排序前后的堆数组来盯这一条。
- **51** 在栈上造一个"影子堆" `cp`：`buf` 指向 `out`、`n` 设为 `cnt`。**它是 `TopK` 类型的，不是新类型**——直接复用 7 行的 `sift_down`，一行重复代码都没有。栈上这个 `TopK` 只有三个标量字段，几十字节，用完就消失。
- **52** 建堆。**从 `cnt/2 - 1` 倒着往下走**，这是 Floyd 建堆法：完全二叉树里下标 ≥ n/2 的都是叶子、单个元素天然满足堆性质、从那里开始 sift_down 是空转；从 `n/2 - 1`（最后一个非叶）开始往上扫一遍就得到一个合法堆。`i >= 0` 且 `i` 是有符号 `int`，所以能数到 0。
- **53-57** 标准堆排：每次把堆顶（当前最小）换到**未排序区的尾部**，然后把堆的有效长度减一、下沉新堆顶。循环下来最小值依次落到 `cnt-1, cnt-2, …, 1` 的位置，于是整个数组变成**降序**。第 55 行 `cp.n = i` 是关键——**"堆顶所在的那一段"其实不是堆，是已经排好的尾巴**，通过缩小 `n` 让 `sift_down` 不会去动它。
- **58-64** 最后这趟稳定插入排序只做一件事：**同 size 的项按 path 字典序升序**。为什么需要——堆只比较 `size`，大小相同的项在堆里的相对位置完全取决于它们进来的顺序和比较时的平局处理，是不确定的；而榜单要"同一份数据每次输出完全一致"（才能判卷、能写进冻结的 manifest），所以必须再定一个**与到达顺序无关**的次级键。判据是 `tests/test_topk.c:194` 的 `tie_path_ascending`（5/5/5/7 四个项，期望 7:p_c、5:p_a、5:p_b、5:p_d）和 `tools/fixture_check.py:89-92`（整份 `top_files` 清单与 `manifest.json` 逐项相等）。
  - 59-64 是教科书插入排序：拿 `key` 存住手里要插的元素（搬移过程中 `out[i]` 会被覆盖），一路往左挪，**条件里必须带 `out[j].size == key.size`**——只比 path 的话会把不同 size 的项也重排，破坏降序主序。62 行那个超长的 `while` 条件是刻意压行的：它同时表达"还没到头"+"size 相同"+"path 该往前挪"三件事。
  - 为什么用插入排序而不是再排一次：K ≤ 20，K²/4 次比较 vs K log K 次，K=20 时前者 100、后者 86，**差别在噪声里**；而插入排序不挑额外空间、代码四行。稳不稳其实无所谓（用得上的只有相邻同 size 项），但它至少不会把已经对的顺序弄乱。

### 边界与坑

- **`cap <= 0`（K=0）与 `buf=NULL`**：合法输入，全部拒收，`tk_sorted` 返回 0。`tests/test_topk.c:129-134` 把这当成正式用例而不是"非法输入"。
- **溢出与精度**：函数全程用 `int` 存下标，`cap` 也是 `int`，K 上限实际上是 `INT_MAX`；两个真实调用点传的都是 20 和配置算出来的 K，离天花板差着七个数量级，**不需要额外防御**。
- **`size` 相同的处理是"严格大于才换"**：同大小的文件里只有"先来的"能留下，后来的同大小副本被拒收。对 Top 榜来说这是对的（同大小挑谁都是对的，挑最先遇到的最稳定）；但对"列出所有同大小文件"这种需求，这个堆给不了。
- **`tk_sorted` 的 `outcap` 契约**是全文件最容易被误用的地方，头文件里已经用三行把真实行为写死。**这个函数不检查 `outcap`**，它给什么你就收什么。
- **线程安全**：完全没有。`TopK` 是不加锁的可变结构。v2.3.0 之后 `webserver.c` 里的 Top-K 汇总仍然跑在扫描完成的发布路径上（`src/webserver.c:1794-1833`），每根盘各建一个局部 `TopK`，跨根的合并是**先各根出榜、再 `qsort` 全部候选**（`src/webserver.c:1829-1832`）——所以不存在多个线程同时写同一个堆的情况。
- **平台差异**：无。`topk.c` 是纯 C99，不含任何 `#ifdef`，`Makefile:53` 把它和其它内核源文件一起编，三平台行为完全一致。

### 哪些判据盯着它

| 判据 / 脚本 | 位置 | 盯的是什么 |
|---|---|---|
| T2.5 `topk_unit` | `tools/run_tests.sh:53-64` | 单独编 `tests/test_topk.c` + `src/topk.c`，要求 `TK_PASS ≥ 24` 且 `TK_FAIL == 0`。**它和被测文件一起编**，是这个模块唯一的单元级入口 |
| T2.5 `topk_bad_mode` | `tools/run_tests.sh:65` | 反向验证：`test_topk --bad` 往正确结果里注入错项（打乱相邻两项、给首项 size +1），判据必须抓红。反过来，`--bad` 模式下要求**全部 PASS**——它测的是"判据会不会失灵"，不是"实现对不对" |
| K=0 全拒 | `tests/test_topk.c:130-134` | `cap<=0` 那条早退不是装饰，是被要求的 |
| 满堆三条契约 | `tests/test_topk.c:141-157` | 装满→拒小→换大；`evicted_pointer_identity` 断言**指针同一性**；`equal_size_rejected` 钉死"严格大于才换" |
| K > n 与 outcap 陷阱 | `tests/test_topk.c:166-177` | `sorted_outcap_is_heap_prefix` 明确断言 `outcap<n` 时返回的是**堆数组前缀**（2,1）而不是 top-2（4,3） |
| 同 size 次级键 | `tests/test_topk.c:183-194` | `tie_path_ascending` 钉死"降序 + 同 size 路径升序"的完整顺序 |
| 排序不改堆 | `tests/test_topk.c:197-202` | `memcmp` 字节级比对排序前后的堆数组；外加 `sorted_nondestructive` 两次排序结果一致 |
| 流式对账 | `tests/test_topk.c:70-106` | 512 个伪随机文件灌 K=8，与 O(n·K) 慢速参照逐条比对（`same_set`），另查堆形状 `heap_ok` |
| T3 `topk_lists` | `tools/run_tests.sh:67-69` + `tools/fixture_check.py:89-92` | 走真实 CLI（`--dump-json` → `dsight.c`），把整份 `top_files`/`top_dirs` 与 `tests/fixture_data/manifest.json:35-198` 的冻结清单逐项比相等 |
| 冻结指纹 | `frozen.sha256:9` | `tests/test_topk.c` 的 sha256 登记在案——**判卷文件是规格，改了等于改考卷** |
| 接口层非空 | `tools/accept_web.sh:230` | 报告里 `top_files`/`top_dirs` 至少各一项 |
| 参与链接 | `Makefile:53` | `src/topk.c` 在内核源文件列表里 |


---

## 4 · squarified 矩形树图（`src/treemap.c`）

**这个文件负责什么**：`src/treemap.c`（114 行）是一个**纯函数**：给它 n 个带权重的块和一个父矩形，它把这 n 个块的矩形坐标算好，写回调用方的数组里。它不认识文件系统、不认识窗口、不认识 raylib——正是这份"什么都不认识"让它能被单独编译成单测（`tools/run_tests.sh:47` 只把 `tests/test_treemap.c` 和 `src/treemap.c` 交给 gcc）。

**谁在用它**：

- `src/webserver.c:1651` `tm_squarify(items, cnt, canvas);`——`/api/treemap` 接口的布局入口，画布固定 `TMRect canvas = { 0, 0, TM_CANVAS_W, TM_CANVAS_H }`（`src/webserver.c:1631`，`TM_CANVAS_W=1000`、`TM_CANVAS_H=600` 定义在 `src/webserver.c:43-44`）
- `tests/test_treemap.c:56` `int rc = tm_squarify(it, n, p);`——单测
- `tests/test_treemap.c:24` `double a = tm_aspect(r);`——`tm_aspect` 只被单测用（`src/treemap.h:18` 注释也这么写：*"长宽比辅助（单测用）"*）
- `Makefile:53`——参与内核链接

要解决的问题用一句话说清：**一堆大小不一的方块，怎么铺满一个大矩形，并且每个都尽量接近正方形**。细长条上写不下名字、也不好点。

### 数据结构

对外只有两个类型，都在头文件里：

```c
 7  typedef struct { int x, y, w, h; } TMRect;
 8  typedef struct { void *id; uint64_t size; TMRect rect; } TMItem;
```

（`src/treemap.h:7-8`）

- `TMRect` 全是 `int`：**布局域是 1000×600 的逻辑像素坐标，不是真实窗口尺寸**。前端 SVG 用 `viewBox="0 0 1000 600"` 等比缩放，所以布局结果和窗口多大无关，同一份数据在任何机器上画出来的比例完全一样，**也能照着公式手算验证**。代价是 1000×600 下面最小只能画出 1 像素的块——这个代价后面会变成一整节"边界与坑"的内容。
- `TMItem.id` 是 `void *`，本文件从头到尾**不碰它**——`src/treemap.c` 里搜不到一次 `id` 的读写。它存在的唯一理由是让调用方能在布局之后按"我自己的东西"回认每一格（`tests/test_treemap.c:55` 塞的是下标转成的指针 `(void *)(intptr_t)i`）。把布局和"这块是谁"解耦，是这个纯函数能独立测试的前提。**两个真实调用点里只有单测用 `id`**：`src/webserver.c` 干脆不设它，改用一个与 `items` 平行的 `Out outs[]` 数组（`src/webserver.c:1620-1623`、`1643-1650`）记住每一格对应哪个子节点，布局完再按下标配对。两种做法效果一样，前者少一个数组。
- `TMItem.size` 是权重（字节数），`TMItem.rect` 是**输出**。

内部多了一个只在 `.c` 里可见的工作结构：

```c
15  typedef struct {
16      double area;   /* 归一后的像素面积 */
17      uint64_t orig; /* 原始权重（同面积时稳定排序键） */
18      int idx;
19      TMRect rect;
20  } Cell;
```

（`src/treemap.c:15-20`）

- **`area` 是"归一化到像素域的权重"**（归一化＝把不同单位的数换算到同一把尺子上）。原始字节数没有几何意义——1 字节和 1MB 不能直接拿来比面积，所以先乘上 `S/Σsize` 换到"像素面积"。**之后所有几何运算（分行判定、行厚、格宽）都在这个域里做**，这是 1-3 行那句注释的核心主张。
- **`orig` 是原始字节数，唯一的用途是排序时的稳定决胜键**（见 22-28 行的 `cmp_desc`）。`qsort` 不是稳定排序，如果不指定次级键，同样大小的两个项在两次调用里可能前后颠倒，布局就会在两次运行之间跳变。留着原始值几乎不花内存，换来的是"同样的输入永远画出同样的图"——**可判卷**。
- **`idx` 是输入下标**。因为内部要按面积排序（`qsort`），排完之后 `cs[]` 的顺序和 `items[]` 已经对不上了；最后 111 行靠 `idx` 把矩形写回原位。契约是 `src/treemap.h:15` 的"out 顺序=输入顺序（rect 字段写回）"——前端按下标对应数据，这一条不能破。
- `rect` 直接内嵌在 `Cell` 里而不是指针，于是 95-107 行写坐标时是 `cs[i + j].rect = ...`，**没有一次间接寻址**。

#### 排序比较器 `cmp_desc`（`src/treemap.c:22-28`）

```c
22  static int cmp_desc(const void *a, const void *b)
23  {
24      const Cell *x = (const Cell *)a, *y = (const Cell *)b;
25      if (x->area != y->area) return (x->area < y->area) ? 1 : -1;
26      if (x->orig != y->orig) return (x->orig < y->orig) ? 1 : -1;
27      return x->idx - y->idx;
28  }
```

- **25** 主键：面积**降序**。squarified 算法的第一步就是把候选按面积从大到小排好——大块先占地方、位置才好安排。
- **25-26** 用 `!=` / `<` 而不是相减比较：双精度直接相减可能溢出成 `inf`/NaN，而比较运算符对 NaN 是有定义的（全部返回 false），会稳定落到下一级判据，**比相减安全**。
- **26** 次级键：原始字节数也降序。**这一层其实是防御性的**——`area` 是从 `orig` 线性映射来的（`orig/Σ × S`），正常情况下两者同序，只有浮点舍入才可能让两个 `area` 相等而 `orig` 不同。
- **27** 第三级：输入下标升序。**这是最后一道保险**，保证 `qsort` 无论内部怎么排，输出都完全确定。
- 三级比较合起来 = "面积降序，相同则原始大小降序，还相同则原始下标升序"，**完全确定性**。

### 关键函数逐行

#### `double tm_aspect(const TMRect *r)`（`src/treemap.c:8-13`）

```c
 8  double tm_aspect(const TMRect *r)
 9  {
10      if (r->w <= 0 || r->h <= 0) return 1.0;
11      double a = (double)r->w / (double)r->h;
12      return a > 1.0 ? a : 1.0 / a;
13  }
```

- **8-9** 长宽比辅助函数，`src/treemap.h:18-19` 注明"单测用"。它不进 `tm_squarify` 的任何决策路径——**布局算法优化的是"最差比"（`worst_ratio`），不是"某个矩形的比"**，两者是不同的量。
- **10** 退化输入返回 1.0（即"完美方形"）。0 宽 0 高的格子在布局里是合法的（0 字节项、或被挤没的块），**绝不能在这里除零**。返回 1.0 而不是 0 或 `INFINITY`，是因为这个值会进单测的"最差长宽比"统计，返回 1.0 相当于"不贡献问题"。

#### `static double worst_ratio(const Cell *row, int rn, double rowA, double side)`（`src/treemap.c:30-46`）

这是整个算法的"评价函数"：给一行已经选好的格子，算出**这一行里最难看的那个长宽比**。

```c
30  /* 行 [row, row+rn) 在边长 side 下的最差长宽比（像素面积域，经典公式） */
31  static double worst_ratio(const Cell *row, int rn, double rowA, double side)
32  {
33      double worst = 0.0;
34      if (rowA <= 0 || side <= 0) return 1.0;
35      double s2 = side * side;
36      double ra2 = rowA * rowA;
37      for (int i = 0; i < rn; i++) {
38          double si = row[i].area;
39          if (si <= 0) continue;
40          double v1 = s2 * si / ra2;
41          double v2 = ra2 / (s2 * si);
42          double v = v1 > v2 ? v1 : v2;
43          if (v > worst) worst = v;
44      }
45      return worst;
46  }
```

- **31** 参数：`row` 指向这一行第一个格子的下标（即 `&cs[i]`），`rn` 是行内格数，`rowA` 是整行面积和，`side` 是当前剩余区域里"可以铺开"的那条边长。**全部是 `double`，没有一个 `int`**——因为在这个阶段还没做整数化。
- **33-34** 两个退化出口。`rowA <= 0` 只有在所有 `area` 都是 0 时才可能（而 56 行会把 `size=0` 兜底成 1，所以正常路径走不到），`side <= 0` 则是主循环 67 行那个兜底分支漏过来时的保险。**两个都返回 1.0（"很好"）而不是很大的数**，因为返回一个"好成绩"会让贪心继续往这一行里加，而不是立刻换行——退化情况下宁可挤在一行也不要生成一堆 0 宽的碎片。
- **35-36** 平方预计算。`s2 = side²` 和 `ra2 = rowA²` 在循环里要用 `rn` 次，提到外面算一次。**这是这个文件里唯一的"性能优化"，而它省下来的量级在 n ≤ 64 时完全可以忽略**——但它同时也让 40-41 行的公式变得可读，可以直接和纸上推导对照。
- **40-41** 经典公式。设行厚 `t = rowA / side`（行面积 = 长 × 厚），行内第 i 格宽 `= si / t`，于是它的长宽比是 `max(t, si/t) / min(t, si/t)` = `max(t²/si, si/t²)`。把 `t = rowA/side` 代进去、`side²` 记作 `s2`，就得到 `v1 = s2·si/ra2` 与 `v2 = ra2/(s2·si)`。**代码是公式的直接翻译**，这也是为什么这个文件读起来比课本例题还短。
- **42-43** `v1`/`v2` 取大者，再对整行取大者。两次 `max` 的顺序不能反：先取"这一格的长边短边比"，再取"这一行里最差的那个格"。
- **39** `si <= 0` 时 `continue`——注意这会让**这个格完全不参与 `worst`**，也就是说一个 0 面积的格不会拉高整行的评分。理论上有 56 行的兜底后不该出现，但留着它就意味着"零面积的块不参与评价"这条规则不必依赖调用方守不守规矩。
- **45** 返回值是**比值的平方**（不是比值本身）。平方不影响"谁更优"的比较结果（单调），但避免了 `sqrt`，**也让后面 79 行的比较能直接用 `>=`**。

#### `int tm_squarify(TMItem *items, int n, TMRect parent)`（`src/treemap.c:48-114`）

分四段读：准备与归一（50-62）、贪心分行（64-82）、整数化（83-110）、写回（111-113）。

##### 第一段：参数校验、归一、排序（`src/treemap.c:48-62`）

```c
48  int tm_squarify(TMItem *items, int n, TMRect parent)
49  {
50      if (n < 0 || parent.w <= 0 || parent.h <= 0) return -1;
51      if (n == 0) return 0;
52      Cell *cs = (Cell *)calloc((size_t)n, sizeof(Cell));
53      if (!cs) return -1;
54      uint64_t total = 0;
55      for (int i = 0; i < n; i++) {
56          cs[i].orig = items[i].size ? items[i].size : 1;
57          cs[i].idx = i;
58          total += cs[i].orig;
59      }
60      double S = (double)parent.w * (double)parent.h;
61      for (int i = 0; i < n; i++) cs[i].area = (double)cs[i].orig / (double)total * S;
62      qsort(cs, (size_t)n, sizeof(Cell), cmp_desc);
```

- **50** 三种非法输入：负数个块、宽或高非正。**返回 -1 而不是 0**，因为 0 在 `src/treemap.h:11` 里是"成功"。调用方 `src/webserver.c:1651` 干脆不检查返回值（注释写着"只在参数非法时返回非 0；上面已夹好参数"），而 `tests/test_treemap.c:57` 把它钉成一条 `rc` 判据。
- **51** `n == 0` 返回 0（成功且什么都没做）。**这一条不能省**：0 个块时 `calloc(0, ...)` 的返回值可能是 `NULL` 也可能是非 `NULL` 的唯一指针，各家 C 库不一样，直接往下走会撞上 52/53 行的失败路径。**先判 `n==0` 再分配，是把平台差异挡在门外**。
- **52-53** 唯一的动态内存。`calloc` 而不是 `malloc`，是为了让 `rect` 字段在"万一某格没被赋到坐标"时是全 0 而不是垃圾——67-70 行的兜底路径正好会显式赋 0，但 52 行这层保险让"未初始化的矩形"永远不可能流出这个函数。
- **56** **`size == 0` 一律按 1 兜底**（`src/treemap.h:10`：*"size>0；0 视为 1 保底可见"*）。为什么：0 字节的文件如果真分到 0 面积，它在图上就彻底消失了，而接口层的验收判据之一正是"看不见的字节 < 1%"。**先给它一个最小正权重，至少分到一格。**
- **58** `total` 累加。因为 56 行保证每项 ≥ 1，`total >= n >= 1`，**61 行的除法永远除不到 0**——这正是"0 兜底成 1"在数学上的作用：它把 `total == 0` 这个会让整个归一化变成 NaN 的输入从源头消掉了。
- **61** `area = orig / total × S`。这一步之后 `Σarea` **恰好等于 `S`**，于是"面积 ∝ 大小"这个比例关系被翻译成了"面积和 = 画布面积"这个可以逐像素断言的硬性质。**注意乘法顺序**：`orig/total` 先算（值域 [0,1]），再乘 `S`（值域 6×10⁵）；反过来写成 `orig * S / total` 的话中间值会大 6×10⁵ 倍，尾数里丢掉的精度更多。

##### 第二段：贪心分行（`src/treemap.c:64-82`）

```c
64      int rx = parent.x, ry = parent.y, rw = parent.w, rh = parent.h;
65      int i = 0;
66      while (i < n) {
67          if (rw <= 0 || rh <= 0) { /* 不应发生；兜底零格 */
68              for (; i < n; i++) { cs[i].rect = (TMRect){ parent.x + parent.w - 1, parent.y + parent.h - 1, 0, 0 }; }
69              break;
70          }
71          /* 经典方向规则：沿短边铺条——w>=h 时铺左侧竖列(side=高)，否则铺顶横条(side=宽) */
72          int horiz = rw < rh;
73          double side = horiz ? (double)rw : (double)rh;
74          int rn = 1;
75          double rowA = cs[i].area;
76          while (i + rn < n) {
77              double tryA = rowA + cs[i + rn].area;
78              /* 经典条件：加入下一个不会让最差比变差才加入 */
79              if (worst_ratio(&cs[i], rn, rowA, side) >= worst_ratio(&cs[i], rn + 1, tryA, side)) {
80                  rowA = tryA; rn++;
81              } else break;
82          }
```

- **64** 维护"还没铺的剩余区域" `(rx, ry, rw, rh)`。**为什么要显式维护剩余区域，而不是递归地切父矩形**——因为 squarified 是在一条带子上从上往下走，剩余区域是一条不断变短的带子，用四个变量记最直接。
- **67-70** 兜底分支，注释自己都写着"不应发生"。真的发生时（剩余区域被前面的取整吃光了）把剩下的格全部打成 `0×0`，坐标放在**父矩形的右下角** `(x+w-1, y+h-1)`——**放在角落而不是 (0,0) 或越界坐标，是为了仍然落在画布内**。`tools/test_treemap_api.py:76-78` 的"矩形出画布"判据会检查 `x+w <= W && y+h <= H`，一个 0×0 的矩形放在 (W-1, H-1) 恰好贴着边界不算越界；而 79 行的"重叠"判据只检查**有面积**的块（`solid = [i for i in items if area(i) > 0]`，见 `tools/test_treemap_api.py:79`），0×0 的块本来就不参与。**这条兜底路径是照着判据的形状设计的**——它保证"面积和仍然等于画布面积"这条硬性质不被破坏。
- **72** 方向规则：`horiz` 这个变量名有点误导——**它为真时铺的是横条**（从顶往下摞），`rw < rh`（剩余区域高大于宽）时选横条是对的，因为横条的"长度"就是宽度。`rw >= rh`（宽大于等于高）时 `horiz` 为假，铺竖列从左往右排，长度就是高度。**方向永远选"贴着短边切"**，这正是注释里说的"沿短边铺条"。
- **73** `side` = 这一行能铺开的那条边长。横条时 `side = rw`（横向可铺宽度），竖列时 `side = rh`（纵向可铺高度）。**这个 `side` 随后同时充当两个角色**：87-91 行算行厚时的除数、以及 `worst_ratio` 里的 `s2 = side²`。名字叫 "side"（边长）而不是 "width"/"height"，就是为了让它能同时表示两者。
- **74-75** 每一行**至少放一个格子**（`rn = 1`）。这是必须的：78 行的条件本质上是"加下一个会不会变差"，但如果没有"至少一个"的兜底，某个极端权重（比整个画布还大）会让所有加入尝试都判负，最后 `rn = 0` → 主循环 `i += 0` → **死循环**。
- **76-82** 贪心核心。逐个尝试把 `cs[i+rn]` 拉进这一行，比较"加入前"和"加入后"的最差比：**只有不变差才加入**（79 行的 `>=`）。加了就更新 `rowA`（整行面积）和 `rn`（行内格数），否则 `break` 收行。
  - 79 行用 `>=` 而不是 `>`：平局时**继续加**。两种写法都能终止，但 `>=` 倾向于把行填得更满、块数更少；更重要的是**它是确定性的**（`>=` 与 `>` 在浮点上可能因为舍入给出不同答案，而 `>=` 的"相等"至少是一个良定义的条件）。
  - `worst_ratio` 被调用了两次，每次内部是 `O(rn)`，所以这一段的复杂度是 `O(rn²)`。n 上限是 `TM_MAX_N = 64`（`src/webserver.c:46`），`64² = 4096` 次浮点运算，**完全不是瓶颈**——这和"教科书上会强调这里可以二分"是同一件事的两面。
  - **贪心在哪**（`docs/课程设计报告.md:456` 解释过这个词）：每一步只做当下看着最划算的决定，不回头通盘重排。Bruls 等 2000 年的原论文证明了这种策略在温和分布下能得到接近最优的方正度——**"接近最优"而不是"最优"**，这一点在下面的"边界与坑"里会变成一个真实的验收标准分歧。

##### 第三段：整数化（`src/treemap.c:83-110`）

```c
83          /* 行厚 t：非末行 = ceil(rowA/side)（夹到剩余），末行吸收全部剩余 */
84          int t;
85          int is_last = (i + rn >= n);
86          if (is_last) t = horiz ? rh : rw;
87          else {
88              t = (int)((rowA + side - 1.0) / side);
89              if (t < 1) t = 1;
90              if (horiz) { if (t > rh) t = rh; } else { if (t > rw) t = rw; }
91          }
92          int span = horiz ? rw : rh;
93          int pos = horiz ? rx : ry;
94          int used = 0;
95          for (int j = 0; j < rn; j++) {
96              int cl;
97              if (j == rn - 1) cl = span - used; /* 末格吃剩余 → 精确 */
98              else {
99                  cl = (int)(cs[i + j].area / (double)t);
100                 int reserve = rn - 1 - j;
101                 if (cl > span - used - reserve) cl = span - used - reserve;
102                 if (cl < 0) cl = 0;
103             }
104             if (horiz) cs[i + j].rect = (TMRect){ pos, ry, cl, t };
105             else       cs[i + j].rect = (TMRect){ rx, pos, t, cl };
106             pos += cl; used += cl;
107         }
108         if (horiz) { ry += t; rh -= t; } else { rx += t; rw -= t; }
109         i += rn;
110     }
```

- **83** 这段注释是整个文件的算法核心一句话：**行厚向上取整（夹到剩余），末行吃光剩余，行内最后一格吃光剩余长度**。三条规则合起来才换来"Σ(宽×高) 恰好等于父面积，一个像素不多不少"。
- **85-86 末行直接吃掉整条剩余厚度**。**为什么末行要特殊对待**：非末行用 `ceil` 是为了保证"行内所有格子的宽度加起来 ≤ span"（91 行夹取整就干这件事）；末行也用 `ceil` 的话，那一行的总面积会超过它应有的份额，几行累积起来的舍入误差就会在画布右下角留下一块空洞，或者反过来溢出边界。**"末行吸收剩余"是让总和精确的第一个锚点。**
- **88 `ceil` 用 `(rowA + side - 1.0) / side` 手写**，而不是 `<math.h>` 的 `ceil()`。这个文件**没有包含 `<math.h>`**（`src/treemap.c:4-6` 只包了 `treemap.h`、`stdlib.h`、`string.h`），加了头文件就多一个链接期依赖（某些平台上 `ceil` 会被内联成 SSE 指令）；`(int)` 转换顺带把"向下取整到整数像素"也做了。**代价是溢出**：`rowA + side - 1.0` 在 rowA 极大时会溢出 `double` 的有效精度，但 rowA ≤ S = 6×10⁵，离双精度天花板差十几个数量级。
- **89-90 双向夹取**：`t < 1 → 1` 保证行厚至少 1 像素（否则整行变成 0 高，几何上就消失了）；`t > rh/rw → rh/rw` 保证不越出剩余区域。写成两个分支而不是 `min(t, horiz ? rh : rw)` 只是分支预测友好，**不影响正确性**。
- **92-94** `span` = 这一行可铺开的长度，`pos` = 当前起笔位置，`used` = 已经用掉多少。**`used` 是"精确铺满"能成立的关键**：每一格都靠 `used` 知道自己前面占了多少。**97 是第二个锚点——行内最后一格 `cl = span - used`**，不管前面那些格因为取整多占了还是少占了，最后一格**把差额全部吃掉**，于是 `Σcl` 精确等于 `span`。**99** 非末格宽 `= area / t`（向下取整）：格宽 `w × t = area`，直接解出来就是 `area / t`。
- **100-102 `reserve` 是给后面还没分配的格子预留的像素数**（每格至少 1 像素），100 行算的 `rn - 1 - j` 就是"严格在 j 之后的格子数"。**不给这个预留，前面某个格子的 `floor` 误差可能把 `span` 吃光，后面的格子全变 0 宽**；101 行是钳位，102 行防它变负。
  - 举例：一行 3 格、`span=2`、`t=1`，三格面积各约 0.66。`j=0` 时 `cl = floor(0.66) = 0`、`reserve = 2`、`span-used-reserve = 0`，得 0；`j=1` 同理得 0；`j=2` 是末格，`cl = 2-0 = 2`。结果是 `0×1、0×1、2×1`——前两格被挤没了，**面积仍然精确铺满**。这正是 67-70 行那个兜底分支存在的同类情形：取整天然会挤死小块。
- **104-105 组装矩形**：**横条时 `x=pos, y=ry, w=cl, h=t`；竖列时 `x=rx, y=pos, w=t, h=cl`**——同一个 `(cl, t)` 在两种方向下只是换了轴。104 行 `if (horiz)` 和 105 行 `else` 写在同一行的等号两侧，是刻意的对齐，一眼能看出两条路是镜像的。
- **108 这一行铺完，剩余区域收缩 `t`**：横条时 `ry` 下移 `t`、`rh` 减 `t`；竖列时 `rx` 右移 `t`、`rw` 减 `t`。**收缩的是"垂直于行方向"的那条边**（横条的厚度在 y 上，所以动 y）。收缩之后 72 行的方向判断会**重新算一次**，所以带子形状变了方向也可能跟着变。**109** `i += rn` 推进到下一行起点，**`rn` 至少为 1（74 行），所以主循环一定终止**。

##### 第四段：写回（`src/treemap.c:111-114`）

```c
111     for (int k = 0; k < n; k++) items[cs[k].idx].rect = cs[k].rect;
112     free(cs);
113     return 0;
114 }
```

- **111** **按 `idx` 写回输入顺序**。`qsort` 之后 `cs[k]` 排的是面积序，但 `cs[k].idx` 记着它原本在 `items` 里的位置。这一行是"输出顺序 = 输入顺序"这条契约的全部实现，也是 18 行那个 `int idx` 存在的唯一理由。**112 是全函数唯一的 `free`**（52 行之后只可能走到这里，**没有泄漏的可能**），**113** 返回 0。

### 边界与坑

- **它不做什么**：`tm_squarify` 只算矩形，**不管颜色、不管标签、不管点击、不管父子嵌套**。整棵目录树**不参与布局**——点一层、画一层，底下有多少文件都不影响速度（`docs/课程设计报告.md:463`）。"哪些块该画、画不下怎么办"是接口层的事（`src/webserver.c:1635-1666`），不是这个函数的事。这条边界划得很干净，也是它能被单独编译单测的前提。

- **退化情形**：
  - `n == 0` → 返回 0，什么都不做（51 行的专门分支，理由见上）。
  - 权重全为 0 → 被 56 行兜底成全 1，布局照常，永远不会除零。
  - 单个权重远大于其余之和 → 它自己独占一行（74 行的 `rn=1` 兜底），拿到接近整块画布，**长宽比会非常难看**。这是算法性质，不是 bug。
  - **几何长尾序列**（512/256/128/…/1）→ 单测 `--bad` 专门证明这时 squarified **不收敛于长宽比 < 2**（`tests/test_treemap.c:92-99`）。`src/treemap.h:12-14` 把这件事写进了头文件注释，接口层验收判据因此从"长宽比 < 2.01"改成"**面积误差 ≤ 5%**"。真实数据也印证了这个改动：fixture 的 `green` 目录里有一个占 25% 面积的大块长宽比 **2.28**（`docs/课程设计报告.md:469`）。

- **整数取整会挤死小块**：这是本文件最真实的一个性质。经典 squarified 的浮点输出里每个块都严格按比例，而 1000×600 的整数画布上，一个只占 0.03% 面积的块四舍五入后就是 0 像素。**处理规则必须偏袒"真有内容的"，而不是偏袒"最小的"**（`docs/课程设计报告.md:477`）。接口层为此加了两条规矩（`src/webserver.c:1652-1666`）：
  - 谁真有字节却被挤成 0 面积，就把最小的那些并进「其余」重排（最多 `TM_MERGE_TRIES = 8` 次，`src/webserver.c:47`）；
  - **几字节的碎屑桶被挤没就算了，真实块一个都不许给它让位**。这条方向是被实测纠正过的：第一版为了给一个 **6 字节**的 `note.txt` 腾地方，把 **17.6% 的 `sub` 文件夹**并进了「其余」——真实块给碎屑让位，方向反了。现在有专门的"窄目录"专测盯着（`tools/test_treemap_api.py:362-391`）。

- **「其余」桶参与布局**：子项多于 n 时只画最大的 n-1 个，其余合成一块，它的**面积等于那些项大小之和**（`src/webserver.c:1641-1647`）。所以"面积＝大小"对没画出来的项同样成立，`Σ项大小 == 这一层总大小` 是可断言的（`tools/test_treemap_api.py:88-90`）。**算法本体一行没改**，全在接口层。

- **平台差异**：无。`qsort` 在各平台都可用（MSVCRT 与 glibc 的排序算法不同，但因为 `cmp_desc` 是完全确定的三级比较，**结果一致**）。文件不含任何 `#ifdef`，`frozen.sha256:1` 登记了它的 sha256。

- **不可重入但也无状态**：所有状态都在栈上或一次分配的 `cs` 里，没有全局变量，**天然线程安全**（`src/webserver.c` 的 HTTP 线程各自调，互不干扰）。

### 哪些判据盯着它

| 判据 / 脚本 | 位置 | 盯的是什么 |
|---|---|---|
| 冻结指纹 | `frozen.sha256:1` | **`src/treemap.c` 本身**在冻结名单里——它是"规格"文件，交付时 `sha256sum -c` 必须过 |
| T2 `treemap_normal` | `tools/run_tests.sh:39-50` | 只把 `tests/test_treemap.c` + `src/treemap.c` 交给 gcc（`run_tests.sh:47`），要求 `TT_PASS ≥ 9` 且 `TT_FAIL == 0` |
| T2 `treemap_bad_mode` | `tools/run_tests.sh:51` | 反向验证。两个反例：①几何长尾序列 `512..1`（`tests/test_treemap.c:93-94`）——要求既"仍铺满"（`geom_tail_cover`）**又"长宽比确实 ≥ 2 抓了红"**（`geom_tail_red`）；②人为注入 10×1 的畸形矩形。`--bad` 模式要求全 PASS |
| 面积和 = 父面积 | `tests/test_treemap.c:58-64` | `diff <= 1`（`caseA` 100×60、`caseB` 150×90 各一组权重）——97/88/83 行那三条锚点规则的直接产物 |
| 像素级覆盖 | `tests/test_treemap.c:31-49` + `:68` | `exact_cover` 用一张 `w×h` 的字节网格逐像素 `++g[...] != 1` 检查，再全表扫一遍必须都是 1。**面积和相等只能证明总量对，覆盖法才能排除"重叠 + 留洞互相抵消"**（文件头 3-4 行自己说了这个理由） |
| 长宽比 | `tests/test_treemap.c:65-67` | 正常模式下 `wa < 2.0`；`--bad` 模式用长尾序列证明这条判据**会红**（即它不是永远绿的假绿灯） |
| 手算小例 | `tests/test_treemap.c:83-89` | 两个等大 cell 铺 2×1 → 两个 1×1，`tiny_exact` 同时查面积和与覆盖 |
| `tm_aspect` 边界 | `tests/test_treemap.c:23`、`src/treemap.h:18-19` | `w<=0 \|\| h<=0` 的 0 面积块被跳过；这个辅助函数不进布局决策，只服务单测 |
| T9 `treemap_api` | `tools/run_tests.sh:155-157` | 起服务真扫 fixture 跑 `/api/treemap`，要求 `TM_PASS ≥ 12` 且**无任何 `TM_FAIL`** |
| T9 `treemap_selftest` | `tools/run_tests.sh:159` | 离线自检：内置"好响应"必须零失败，六种坏响应（`move`/`aspect`/`distort`/`size_sum`/`invisible`/`agg`，见 `tools/test_treemap_api.py:179-196`）必须**全部被抓红** |
| 接口 11 条数值判据 | `tools/test_treemap_api.py:61-159` | ①`Σ面积 == 1000×600`（`:71-73`）②矩形都在画布内 + **有面积的块互不重叠**（`:76-85`）③`Σ项大小 == 目录总大小`（`:88-90`）④面积最大的块 = size 最大的项（`:93-98`）⑤**看不见的字节 < 1%**、且千分之一以上的真实块不许没面积（`:102-107`）⑥真实块面积误差 ≤ 5%（`:112-119`）⑦「其余」桶 ≤ 50% ⑧大块长宽比 < 3（`:122-124`）⑨与 `/api/list` 对拍 size/tier ⑩「其余」块 count/size 自洽（`:147-158`） |
| 多目录巡检 | `tools/test_treemap_api.py:316-343` | 8 个子目录（`green`、`green/temp`、`s`、`dup`、`yellow`、`red`、`locked`、`g`）逐个过一遍，并记录真实块最大面积误差 / 其余桶最大误差 / 最大长宽比——报告里 2.80% 这个数就是这条打印出来的 |
| 窄目录专测 | `tools/test_treemap_api.py:362-391` | 4 个子项里塞一个 **6 字节**碎屑，断言真实块不许被挤掉，且看不见的字节 `6/510030` |
| 同一脚本在接口验收里再跑一遍 | `tools/accept_web.sh:642-650` | `treemap_api` 与 `treemap_selftest` |
| 接口层的合并重排 | `src/webserver.c:1635-1666` | 「其余」桶聚合、0 面积块复查、最多 8 次重排、碎屑桶挤没就算了 |
| 画布尺寸常量 | `src/webserver.c:43-47` | `TM_CANVAS_W/H = 1000/600`、`TM_DEFAULT_N = 30`、`TM_MAX_N = 64`、`TM_MERGE_TRIES = 8` |
| 参与链接 | `Makefile:53` | `src/treemap.c` 在内核源文件列表里 |


---
