> 本卷属于《代码精读手册》：**手写 HTTP 服务 19 个接口；纯函数层**。回索引：[../代码精读手册.md](../代码精读手册.md)
> 上一卷：[05-删除与回收站.md](05-删除与回收站.md) ｜ 下一卷：[07-平台层与窗口.md](07-平台层与窗口.md)

## 9 · 手写 HTTP 服务：19 个接口与三道门（`src/webserver.c`）

**这个文件负责什么**：把界面那 19 个"喊话"翻译成对扫描/去重/回收站/永久删除的实际动作，再把结果用手写 JSON 递回去；顺带当一个极小的静态文件服务器把加密内嵌的界面发出去。全程不引任何第三方网络库。

先解释三个只在这份文档里反复出现的词：**回环地址**＝`127.0.0.1`，只有本机能连；**令牌**＝程序启动时随机生成的一串 32 位十六进制，相当于"暗号"；**CSRF**＝你开着本机服务时，浏览器里另一个坏网页趁机往 `127.0.0.1` 发请求驱动你的程序删文件。

**谁在用它**（grep 实测调用点）：

- `src/dsight.c:89`　`rc = web_serve(0, NULL);`——应用窗口这条路走不通时退回"起服务 + 开浏览器"。
- `src/dsight.c:171`　`rc = web_serve(port, rootarg);`——`--serve` 命令行入口。
- `src/appwin.c:711`　`if (web_serve_background(0, ..., g_url, sizeof g_url, 8000) != 0)`——窗口宿主用后台线程那条路，把含令牌的完整地址拿去做导航。
- `src/appwin_mac.m:67` / `src/appwin_gtk.c:60`　同一个 `web_serve_background` 调用的另两份平台实现。

### 9.0 这个文件由哪几块组成

2622 行里塞了七块互相独立的东西。下面这张表是后面逐行讲的地图，先记住"我要找的东西大概在哪一段"：

| 块 | 行号区间 | 干什么 | 关键函数 |
|---|---|---|---|
| ① 请求读取与解析 | `1-299`（工具）、`2268-2318`（主循环读字节） | 请求行切分、头部块拼装、`Content-Length` 处理、URL 解码、请求体 JSON 取值 | `url_decode` `query_param` `json_get_string` |
| ② 令牌与 Host 白名单（三道门） | `575-722`，落点在 `2320-2345` | 启动生成随机令牌、只存哈希；`Host` 必须本机回环名 | `token_generate` `ct_eq` `header_line` `token_ok` `host_ok` |
| ③ 路由与接口分发 | `2347-2614` | 一条长 `if/else if` 链把 19 条路由分派到各自的实现 | `web_serve` 的主循环体 |
| ④ 静态资源与 MIME | `1935-2053` | 安全响应头、按扩展名定 MIME、内嵌资源解密→发送→擦除 | `SEC_HEADERS` `send_resp_ex` `serve_static` |
| ⑤ JSON 与动态缓冲 | `49-90`、`1974-1984` | 可增长的字符串缓冲 `SB`、字符串转义、JSON 直接往缓冲里拼 | `SB` `sb_grow` `sb_json_str` `send_json_sb` |
| ⑥ 后台作业与轮询 | `306-573`、`2496-2585` | 删除/选目录这种几十秒的活挪到线程，接口立刻回 202，页面轮询状态 | `TrashJob` `trash_submit` `emit_trash_status` `pick_thread` |
| ⑦ 守卫链 | `1299-1718`、`2055-2085`、`2521-2552` | 任何"按用户给的路径动手"的地方：绝对化 → 在扫描根内 → 在树里找得到 → 扫描就绪 | `under_scanned_root` `find_node_by_abs` `tier_of_path` `handle_list` `handle_treemap` |

文件顶部那段注释把整个并发模型讲完了，先读一遍：

```c
1  /* 最小 HTTP/1.1 服务（手写，无第三方依赖；Windows=winsock / POSIX=BSD socket，差异收在 xplat 网络段）：
2   * 主线程 accept+应答（Connection: close），扫描在独立线程分帧推进。
3   * 共享状态一把互斥量（XMutex）：扫描线程只在批间隙写 status；
4   * 结果（Scanner/DupGroup）的读取门槛=phase=="ready"（在锁内置位），
5   * 重扫时在锁内先释放旧结果——报告构建全程持锁，天然互斥。 */
```

- **2** `Connection: close`＝每个请求发完就关连接。好处是不用管长连接的粘包/超时状态机，坏处是每 0.4 秒一次的轮询每次都要重新握手——本机回环上这个代价可以忽略。
- **4** 这行是整个守卫链的根据：扫描是**分帧推进**的（`scan_step_ms(s, 40)` 一帧最多 40ms，见 `903`），扫描线程会不停扩容/搬移节点数组。所以 `phase!="ready"` 时读那棵树等于读一块正在被 `realloc` 的内存。
- **5** 重扫前先释放旧结果、报告构建全程持锁，这两条合起来才让"读结果"和"换结果"天然互斥，不用再加一层引用计数。

平台的差异收在 `xplat.h` 与那两个平台实现文件里。`xplat.h` 全文只有一处 `#ifdef _WIN32`（`src/xplat.h:150-166`），而且只解决"哪个类型名"：把 winsock 的 `SOCKET`/`INVALID_SOCKET`/`closesocket` 对上 POSIX 的 `int`/`-1`/`close`。另一类差异是 MSVC 的函数名——`src/webserver.c:31-34` 用四个 `#define` 把 `strtok_s`/`_stricmp`/`_strnicmp`/`_strdup` 翻译成 POSIX 标准名，签名一模一样，业务代码一次写完两边都编过。

固定上限全在 `37-47`：`MAX_HEADER` 16KB（头部块上限）、`MAX_BODY` 1MB（`2273`/`2288` 两处用它兜住"别让一个坏客户端把内存写爆"；删除接口只传一个 `{"path":"..."}`，1MB 绰绰有余）、`TOPK` 20、`TIER_MAX_ITEMS`/`DUP_MAX_ITEMS` 50（前者**定义了但代码里没用到**，见 9.8）、`TM_CANVAS_W/H` 1000×600、`TM_DEFAULT_N` 30、`TM_MAX_N` 64、`TM_MERGE_TRIES` 8。

`42-44` 那行注释值得单拎出来：**画布固定成 1000×600 的逻辑坐标**，前端自己等比缩放到窗口大小。这样"面积和 == 600000"这条判据可以直接在 JSON 上验算，不必关心用户屏幕多大。

---

### 9.1 请求读取与解析

#### ① 动态字符串缓冲 `SB`（`src/webserver.c:55-95`）

整个文件里凡是"要拼一串还不知道多长的字节"的地方，都往 `SB` 里塞。它就是 `len/cap/buf` 三件套：

```c
50  typedef struct { char *buf; size_t len, cap; } SB;
51  static void sb_grow(SB *s, size_t l)
52  {
53      while (s->len + l + 1 > s->cap) {
54          size_t nc = s->cap ? s->cap * 2 : 4096;
55          char *p = (char *)realloc(s->buf, nc);
56          if (!p) {
57              /* 失败：丢掉半截输出并把状态归零（旧实现直接 return，调用方会继续往旧小缓冲写 → 越界）。
58               * 归零后 sb_addn 的空缓冲保护接手；send_json_sb 对空缓冲兜底回 "{}"。 */
59              free(s->buf);
60              s->buf = NULL;
61              s->len = s->cap = 0;
62              return;
63          }
64          s->buf = p; s->cap = nc;
65      }
66  }
67  static void sb_addn(SB *s, const char *str, size_t l)
68  {
69      sb_grow(s, l);
70      if (!s->buf) return;
71      memcpy(s->buf + s->len, str, l);
72      s->buf[s->len + l] = 0;
73      s->len += l;
74  }
75  static void sb_add(SB *s, const char *str) { sb_addn(s, str, strlen(str)); }
```

- **50** `+1` 是给结尾那个 `'\0'` 留的位置——`72` 行要写 `s->buf[s->len + l] = 0`，这行是所有 C 字符串函数的隐含约定。
- **53** 用 `while` 而不是 `if`：一次调用可能点着名要几 MB，倍增一次不够就再翻一倍。首次分配 4096 而不是 1，省掉 `/api/ping`（11 字节）这种小响应的一串 `realloc`。
- **56-63 这是一个踩过的坑的修法**：老版本 `realloc` 失败直接 `return`，可 `s->buf` 还指着那块小缓冲、`s->len` 也没归零，调用方接着往里写就是**堆缓冲区溢出**。现在失败即"整块作废、清零"，`70` 行一看到 `!s->buf` 就直接返回。整个模式是：**分配失败不试图抢救，诚实地变成"没有输出"**。
- **69-70** 顺序不能反：先扩、再判空，反过来就是"空指针解引用"。**71** 用 `memcpy` 而不是 `strcat`，因为 UTF-8 中文路径里会出现 `0x80-0xFF` 的字节，`str*` 系列按 C locale 处理时会当成字符串结束符。

字符串转义（`77-90`）是 JSON 生成里唯一"不能省"的一步：

```c
76  /* JSON 字符串字面量（转义；UTF-8 原样透传） */
77  static void sb_json_str(SB *s, const char *str)
78  {
79      sb_addn(s, "\"", 1);
80      for (const char *p = str; *p; p++) {
81          unsigned char c = (unsigned char)*p;
82          if (c == '"' || c == '\\') { sb_addn(s, "\\", 1); sb_addn(s, p, 1); }
83          else if (c < 0x20) {
84              char t[8];
85              snprintf(t, sizeof t, "\\u%04x", c);
86              sb_add(s, t);
87          } else sb_addn(s, p, 1);
88      }
89      sb_addn(s, "\"", 1);
90  }
```

- **81** 强制转 `unsigned char` 再比。直接用 `char` 比，`c >= 'A' && c <= 'Z'` 在有符号平台上是先符号扩展再比——中文路径里的高位字节会变负数，两个分支都判不中，然后走 `87` 原样输出。安全上不出事（高位字节在 JSON 里是合法的 UTF-8），但这是刻意写清的类型转换。
- **82-83** 只转义引号、反斜杠和控制字符，**UTF-8 原样透传**。中文路径如果被转成 `\uXXXX` 会变成 6 个字符，字节数对不上。`c < 0x20` 是所有不能直接出现在 JSON 字符串里的控制字符（换行、回车、制表符…），文件名里出现 `\n` 是现实存在的（Windows 允许）。

#### ② 请求体 JSON 取值与 URL 解码（`src/webserver.c:98-227`）

前端提交删除请求发的是 `{"path":"D:\\foo\\bar.bin"}`——`JSON.stringify` 的标准转义。服务端要把 `path` 抠出来，就得反着做一遍。这里**没有**引入 JSON 库，而是手写了两个"够用就好"的取值器加两个解码工具。`93-99` 是 `hexv`（一个十六进制字符转数值，非法返回 -1），`100-108` 是 `utf8_from_codepoint`（标准 UTF-8 编码器，`0x80/0x800/0x10000` 三个分界决定发 1/2/3/4 字节，四行结构一样只是位移不同：`12/6`、`12/6/0`、`18/12/6/0`）。

`json_get_string`（`110-166`）的核心在"找 key"：

```c
109  /* 从 JSON 对象体取 key 的字符串值；缺失返回 NULL（malloc，调用方 free） */
110  static char *json_get_string(const char *body, const char *key)
111  {
112      if (!body) return NULL;
113      size_t klen = strlen(key);
114      for (const char *p = body; (p = strstr(p, key)) != NULL; p += klen) {
115          if (!(p > body && p[-1] == '"' && p[klen] == '"')) continue;
116          const char *v = p + klen + 1;
117          while (*v == ' ' || *v == '\t') v++;
118          if (*v != ':') continue;
```

- **114** `strstr` 全串找 key 是最快的做法，但它一定会**误命中**：请求体 `{"note":"xpath=1"}` 里找 `path` 会中。所以 **115** 补一刀：命中点的前一个字符必须是 `"`、后一个字符也必须是 `"`。这一行是"子串命中"与"真 key"的区别。
- **116-118** 跳空格和冒号。`JSON.stringify` 默认不留空格，但手写客户端可能会；key 后面按 JSON 语法必然紧跟冒号。

值的那段（`124-161`）逐字符走：`\` 后跟 `"` `\` `/` `n` `t` `r` `b` `f` 各有对应分支（`128-135`），`\uXXXX`（`136-153`）四位十六进制必须**四位都合法**才处理，否则当普通字符丢过去（不崩、不越界）。`141-148` 处理 UTF-16 代理对：`D800-DBFF` 的高代理后面必须跟一个 `DC00-DFFF` 的低代理，两个合成一个码点大于 `0x10000` 的字符（比如 emoji），`v += 6` 把指针推过低代理的六个字符。**少写这段的话，文件名叫 🗑️ 的目录会解成乱码**——Windows 允许文件名里有 emoji，这不是假想场景。

`json_get_bool`（`169-185`）短得多，只有三行有内容的：

```c
180          if (!strncmp(v, "true", 4)) return 1;
181          if (!strncmp(v, "false", 5)) return 0;
182          return dflt;
```

**182 的提前返回是有意的**：如果值是个对象或数组，`true`/`false` 都匹配不上，此时返回默认值而不是继续在后面乱找——一个 malformed body 不该让服务端去猜。

`url_decode`（`187-200`）：**191** 的三重条件（`%` + 两位合法 hex）少一个判断就会把 `%zz` 这种串解出垃圾字节；`%` 后面如果只查一位，`s[2]` 可能已经是结尾的 `'\0'`——`hexv('\0')` 返回 -1，所以这一步顺序天然安全。**195** 的 `+` 还原成空格是 HTML 表单的规矩；**198** 空输入返回空串而不是 NULL，调用方 `!pdec[0]` 就能判掉。

`query_param`（`203-222`）的 `202` 行注释直接写明了它存在的理由：**"按 '&' 分段定位 name=，只解码该段（防 `path=X&t=T` 把后续参数拼进路径）"**。令牌校验（`694-706`）在 query 里找 `t=`，路径校验在 query 里找 `path=`；不按 `&` 截断就整段解码，令牌会被拼进路径。实现上 `206` 的 `p` 在 `219` 被推到 `amp + 1`，所以 `207` 的 `strncmp` 天然只可能在段首命中——这就是"按段定位"。

#### ④ 主循环：把字节读成一个请求（`src/webserver.c:2288-2338`）

这是整个文件最容易出 bug 的一段，`2272-2309` 那圈循环把"读完头部、读完 body"两件事做完了：

```c
2268          char hdr[MAX_HEADER + 1];
2269          size_t hgot = 0, hlen = 0, clen = 0;
2270          int okreq = -1;
2271          char *body = NULL;
2272          for (;;) {
2273              if (hgot >= MAX_HEADER) break;
2274              int r = xnet_recv(cs, hdr + hgot, (size_t)(MAX_HEADER - hgot));
2275              if (r <= 0) break;
2276              hgot += (size_t)r;
2277              hdr[hgot] = 0;
2278              char *end = strstr(hdr, "\r\n\r\n");
2279              if (end) {
2280                  hlen = (size_t)(end - hdr) + 4;
2281                  /* Content-Length 只在头部块内找：body 里出现同样字样不算声明 */
2282                  char hsave = hdr[hlen];
2283                  hdr[hlen] = 0;
2284                  const char *cl = strstr(hdr, "Content-Length:");
2285                  if (!cl) cl = strstr(hdr, "content-length:");
2286                  if (cl) clen = (size_t)strtoull(cl + 15, NULL, 10);
2287                  hdr[hlen] = hsave;
2288                  if (clen > MAX_BODY) break;
2289                  body = (char *)malloc(clen + 1);
2290                  if (!body) break;
2291                  size_t have = hgot - hlen;
2292                  if (have > clen) have = clen;
2293                  memcpy(body, hdr + hlen, have);
2294                  while (have < clen) {
2295                      int r2 = xnet_recv(cs, body + have, (size_t)(clen - have));
2296                      if (r2 <= 0) break;
2297                      have += (size_t)r2;
2298                  }
2299                  if (have != clen) {
2300                      /* 短读（对端半截就断/超时）：宁可回 400，也绝不把未初始化的堆尾巴当 JSON 解析 */
2301                      free(body);
2302                      body = NULL;
2303                      break;
2304                  }
2305                  body[clen] = 0;
2306                  okreq = 0;
2307                  break;
2308              }
2309          }
```

逐行说：

- **2268** 16KB 栈上数组。`+1` 给 `2277` 的 `hdr[hgot] = 0` 留位——收多少写多少之后立刻补终止符，下面所有 `strstr`/`sscanf` 才安全。
- **2273** 头部没读够 16KB 就放弃。防的是"客户端连上来不发 `\r\n\r\n` 却一直发"——没有这道闸，一个客户端能把内存写爆。
- **2274** 一次 `recv` 不保证拿全。TCP 是字节流，边界由应用层自己找。所以 `hgot` 是累加的，`2272` 的 `for(;;)` 会一直读到凑齐；`2278` 找 `\r\n\r\n`（头部块和 body 的分界）而不是"读一行"，因为一次 `recv` 可能把多行甚至 body 的一部分都带回来了。
- **2282-2283 / 2287 这三行是一组**：`hdr` 是连续数组，`end` 指向中间那个 `\r`，`hdr[hlen]` 是 body 的第一个字节。`strstr` 需要一个 `'\0'` 结尾的字符串，所以**临时把那个字节存下来、写成 0、搜完再原样还回去**。少一步还回去，body 第一个字节就被吞了。
- **2281 的注释是这个地方踩过的坑**：不这么截，`Content-Length: 123` 这串字样如果出现在 body 里（比如用户要删的路径名就叫 `Content-Length: 999`），服务端会当成声明，`clen` 变成 999，然后去 malloc 999 字节并等 999 字节——**一个路径名就能让请求挂住**。
- **2285** 只查首字母大写和小写两种。HTTP 规定头字段名不区分大小写，但浏览器和 curl 只会发这两种；真要严谨就得用后面 `header_line` 那套逐行折叠。**这是已知的一处不彻底**：一个手写的 `CONTENT-LENGTH:` 大写客户端会被当成"没有长度"，body 读 0 字节，然后走 400。**失败是安全的**，只是错误信息会误导。
- **2288** `clen > MAX_BODY` 直接 break。注意是 `>` 不是 `>=`，`MAX_BODY` 本身是允许的。
- **2291-2293** 第一次 `recv` 常常把 body 的开头几个字节一起带回来了，这几字节已经躺在 `hdr` 里，直接搬到 `body`。`2292` 的 `have > clen` 截断处理"带过头"的情况。**2294-2298** 循环补齐剩下的；`r2 <= 0` 说明对端断了或超时（`2266` 设了 30 秒超时）。
- **2299-2303 这是安全扫描（`docs/课程设计报告.md` 7.17 第 5 条）改出来的一处真修复**。老版本短读时**没有 free、也没有把 `body` 置 NULL**，直接 `break` 出外层；`2319` 的 `free(body)` 会执行所以还不算泄漏，但 `okreq` 停在 `-1`，`body` 指向一块 malloc 出来、只填了 `have` 字节的内存——后面照样能走到 `json_get_string(body, "path")`，等于**去读一段未初始化的堆内存当 JSON 解析**。改成短读即 `free` + 置 NULL + `break`，`2616-2618` 那个 `else` 分支回 400。
- **2306** `okreq = 0` 是"请求完整"的成功标记，初始值 `-1` 是"还没收全"。

拿到完整请求之后切请求行（`2311-2318`）：

```c
2311              char method[8] = "", target[2048] = "";
2312              if (sscanf(hdr, "%7s %2047s", method, target) == 2) {
2313                  char path[2048] = "", query[2048] = "";
2314                  char *q = strchr(target, '?');
2315                  if (q) { snprintf(query, sizeof query, "%s", q + 1); *q = 0; }
2316                  snprintf(path, sizeof path, "%s", target);
2317                  int is_get = strcmp(method, "GET") == 0;
2318                  int is_post = strcmp(method, "POST") == 0;
```

- **2312** `%7s` 写进 8 字节数组、`%2047s` 写进 2048 字节数组——宽度数字都严格小于目标容量一格，`sscanf` 自动补 `'\0'`。这里如果写 `%s` 就是栈溢出。
- **2315** `*q = 0` 就地切断。`q` 指向 `target` 内部（栈数组，可写），`2316` 再 `snprintf` 一份到 `path`。用三个独立缓冲是因为后面的 `header_line` 还要在 `hdr` 里找 `Host`/`Cookie`，`path`/`query` 又要活到路由结束——`target` 只有 2048 字节，三个都可能超。
- **2317-2318** 只认 GET/POST 两种方法。`if (!strcmp(path, "/api/disks") && is_get)` 这种"路径对了方法不对"的组合，会一路落到 `2612-2614` 的 405。

---

### 9.2 令牌与 Host 白名单：三道门

这是整个文件里最该逐行读的一段。三道门分别是：**只绑 `127.0.0.1`**（`2201`）、**Host 白名单**（`713-722`，落在 `2320-2326`）、**令牌**（`591-637`，落在 `2327-2345`）。

#### ① 令牌生成：进程内只存哈希（`src/webserver.c:580-615`）

```c
575  /* ---------- 访问令牌（防浏览器里恶意网页驱动删除接口，即 CSRF） ----------
576   * 启动生成随机 token：页面经 /?t=<token> 进入时种下 HttpOnly Cookie；
577   * 根路径与 /api 下全部端点，三通道任一即可：Cookie、X-Ds-Token 头、query t=。
578   * 跨源网页既读不到 Cookie 也带不了自定义头（会被 CORS 预检拦下），无 token 一律 403。
579   *
580   * 加固（2026-09-28，对抗第三方逆向报告）：进程内**不再常驻明文令牌**——
581   *   · 只存 SHA-256：query/头里的候选原文先哈希，再做定长比较；
582   *   · Cookie 里种的是令牌哈希（64 位十六进制），别处读走 Cookie 也换不回原文；
583   *   · 明文只在启动阶段存在于 g_token_raw（拼一次导航 URL 用），窗口导航完成后由宿主
584   *     调用 web_clear_launch_secrets() 擦掉——校验只认哈希，不依赖明文。
585   * 诚实说明：这是抬逆向成本，不是"防住"（同机进程仍可借调试口/注入获得能力）。 */
586  static unsigned char g_token_hash[32];
587  static char g_token_hash_hex[65];
588  static int g_token_set;
589  static char g_token_raw[33];   /* 仅启动阶段使用；导航完成后清零 */
```

- **576-577** 三条通道的设计依据在 **578**：跨源网页能做的两件事是"发一个简单请求"和"读响应"。它**读不到** `HttpOnly` Cookie（所以走 Cookie 的接口它调不动），也**加不上** `X-Ds-Token` 这种自定义头（浏览器会先发 CORS 预检，服务端不回 CORS 头就等于拒绝）。query `t=` 那一路是给"程序自己打开浏览器"用的首访。
- **580-584 的注释写得非常克制**，值得原样学：这是对一份第三方逆向报告的回应，结论是"抬成本、不承诺防住"。**585 那句诚实说明是重点**：同机进程仍然能拿到能力，所以这套设计的目标只是"挡住浏览器里随便一个坏网页顺手调我的接口"，不是"挡住本机攻击者"。把这个边界写在注释里，比写一句"本模块安全可靠"有用得多。
- **586-589** 四个全局。**`g_token_raw` 的存在时间就是从 `token_generate()` 到 `web_clear_launch_secrets()`**，前台 CLI 模式下这个窗口是"拉起浏览器 + 立刻擦"（`2236`），窗口模式下是"Navigate 返回后"（`src/appwin.c:412`）。

```c
591  static int token_generate(void)
592  {
593      unsigned char raw[16] = { 0 };
594      if (!xrandom(raw, sizeof raw)) return 0;   /* 随机源失败：宁可不启动，也不发可预测令牌 */
595      static const char *HEXD = "0123456789abcdef";
596      for (int i = 0; i < 16; i++) {
597          g_token_raw[i * 2] = HEXD[raw[i] >> 4];
598          g_token_raw[i * 2 + 1] = HEXD[raw[i] & 0xF];
599      }
600      g_token_raw[32] = 0;
601      xsecure_zero(raw, sizeof raw);
602      if (!xsha256(g_token_raw, 32, g_token_hash)) return 0;
603      for (int i = 0; i < 32; i++) {
604          g_token_hash_hex[i * 2] = HEXD[g_token_hash[i] >> 4];
605          g_token_hash_hex[i * 2 + 1] = HEXD[g_token_hash[i] & 0xF];
606      }
607      g_token_hash_hex[64] = 0;
608      g_token_set = 1;
609      return 1;
610  }
```

- **594** 这条也是安全扫描加的（7.17 第 5 条"随机源失败拒绝启动"）。`xrandom` 是系统级 CSPRNG（`src/xplat.h:103`），理论上失败时返回 0。老版本失败就继续用**全零** `raw`，等于给了一个 `00000000000000000000000000000000` 的固定令牌——任何人都能猜到，整套令牌机制形同虚设。现在失败直接 `return 0`，`2162-2165` 打印 `SERVE_FAIL` 并拒绝启动。
- **596-599** 逐字节拆成两个十六进制字符。**没有用 `sprintf("%02x")` 循环**，直接查表最快也最可控。**601** 立刻擦掉 `raw`——它已经在 `g_token_raw` 里了，留着就是多一份明文。
- **602** 哈希的是**十六进制字符串的 32 个字符**，不是 `raw` 那 16 个字节。这个选择很重要：`token_ok_raw`（`622-630`）收到的候选也是十六进制字符串，两边口径必须一致。Cookie 通道（`683`）则直接比 `g_token_hash_hex`，走的也是十六进制口径。**603-607** 把哈希转成 64 位十六进制，Cookie 里种的就是它。

#### ② 定长比较与令牌比对（`src/webserver.c:618-635`）

```c
612  /* 定长比较：先比长度（异或进结果），再逐字节异或聚合——不随前缀匹配长度提前返回 */
613  static int ct_eq(const char *a, size_t al, const char *b, size_t bl)
614  {
615      unsigned char d = (unsigned char)((al ^ bl) != 0);
616      size_t n = al < bl ? al : bl;
617      for (size_t i = 0; i < n; i++) d = (unsigned char)(d | (unsigned char)(a[i] ^ b[i]));
618      return d == 0;
619  }
```

- **612** 这是**常数时间比较**：循环次数只由 `min(al, bl)` 决定，与"前几位对上了没有"无关。如果写成 `if (a[i] != b[i]) return 0;`，攻击者可以通过测量响应耗时的差异，一个字节一个字节地把哈希猜出来——虽然对 SHA-256 输出来说收益极低，但它是这类比较的**标准写法**，而且写起来只多两行。
- **615** 长度不同也算进 `d`，所以"长度不符"和"内容不符"走同一条路径，不泄露长度信息。**617** 用 `d |= diff` 而不是 `d = diff`——必须**累积**所有差异而不是记最后一个，否则最后一个字节相等就判通过了。

```c
621  /* 候选（32 位十六进制原文）→ 哈希 → 与存储哈希定长比较 */
622  static int token_ok_raw(const char *v, size_t n)
623  {
624      if (!g_token_set || n != 32) return 0;
625      unsigned char h[32];
626      if (!xsha256(v, 32, h)) return 0;
627      int ok = ct_eq((const char *)h, 32, (const char *)g_token_hash, 32);
628      xsecure_zero(h, sizeof h);
629      return ok;
630  }
```

- **624** 长度必须正好 32。放宽成"至少 32"就会留下"前缀对了就行"的口子（`700` 的注释也提了"只看前 32 位"这件事，见下面 `token_ok`）。
- **626** 的第二个参数写死 32：调用方已经保证了 `n == 32`，所以只取前 32 字节是对的。**628** 哈希算完也擦——中间变量 `h` 是一次 SHA-256 的产物，同样是敏感材料。

#### ③ `header_line`：逐行取头部值（`src/webserver.c:644-672`）

```c
639  /* 逐行取某个头部的值（大小写不敏感的名字，值两端空白已剥）；找不到返回 NULL。
640   * 老版本用 strstr 在整个头部块里找令牌子串——那样 Referer 等别的头里带上也能蒙混过关。 */
641  static const char *header_line(const char *hdr, const char *name, size_t *vlen)
642  {
643      size_t nl = strlen(name);
644      for (const char *p = hdr; p && *p; ) {
645          const char *eol = strstr(p, "\r\n");
646          size_t ll = eol ? (size_t)(eol - p) : strlen(p);
647          if (ll > nl && p[nl] == ':') {
648              size_t i = 0;
649              for (; i < nl; i++) {
650                  char a = p[i], b = name[i];
651                  if (a >= 'A' && a <= 'Z') a += 32;
652                  if (b >= 'A' && b <= 'Z') b += 32;  /* 两侧都折叠大小写：只折一侧等于永远不匹配 */
653                  if (a != b) break;
654              }
655              if (i == nl) {
656                  const char *v = p + nl + 1;
657                  const char *end = p + ll;
658                  while (v < end && (*v == ' ' || *v == '\t')) v++;
659                  while (end > v && (end[-1] == ' ' || end[-1] == '\t')) end--;
660                  if (vlen) *vlen = (size_t)(end - v);
661                  return v;
662              }
663          }
664          p = eol ? eol + 2 : NULL;
665      }
666      return NULL;
667  }
```

- **640 的注释是真 bug 的记录**：老版本用 `strstr(hdr, token)` 在整个头部块里搜令牌原文。攻击者只要让浏览器在**任何一个**头里带上这串字（`Referer: http://x/?t=<token>` 就够），校验就过了。这是个"存在子串即通过"的典型漏洞。
- **644-646** 逐行推进。`p` 每轮指向一行的开头，`eol` 是这行的 `\r`，`ll` 是行长（含 `\r\n`）。**647** 两个前置条件：这一行比字段名长、冒号在名字该在的位置。两个都要，否则 `Host:` 这种"名字完全对但没有值"的行会越界。
- **649-654** 逐字符折叠大小写。**`651` 和 `652` 都要折**，注释直接写明了原因：**只折一侧等于永远不匹配**。这是一个真实踩过的坑（`docs/课程设计报告.md:495` 记着"第一版只折叠了一侧，导致 `Host` 永远匹配不上，全站 403"）。设想：`p` 侧折了、`b` 侧没折，比 `Host` 和 `host` 时两个都折成 `h`，看着没事；但比 `HOST` 和 `Host` 时——`a` 折成 `h`、`b` 还是 `H`——**永远不等**。更糟的是这个错误是"全站性的"：所有请求都 403，页面完全打不开，而且日志里看不出是哪一步失败的。
- **658-659** 值两端剥空白。HTTP 允许 `Host:  127.0.0.1` 这样多空格，剥了才不会误判。
- **660** `*vlen` 是**必要的出参**：`Cookie` 头的值可能很长，调用方必须知道它的边界才能安全遍历（`676-689` 就靠它）。返回 `const char*` 却不给长度，调用方只能靠 `strchr` 找 `;`，一旦某个 cookie 值里恰好有个 `;`……虽然合法 cookie 里不该有，但边界不明确就是隐患。
- **664** 推进到下一行。`eol` 为 NULL 说明这是最后一行（尾部没有 `\r\n`），循环终止。

#### ④ `token_ok`：三条通道任一即可（`src/webserver.c:674-714`）

```c
669  static int token_ok(const char *hdr, const char *query)
670  {
671      /* Cookie: ds_token=…；从 Cookie 里精确挑出键名（不是全块子串搜索） */
672      size_t clen = 0;
673      const char *cookie = header_line(hdr, "Cookie", &clen);
674      if (cookie) {
675          char pat[16] = "ds_token=";
676          const char *p = cookie, *end = cookie + clen;
677          while (p < end) {
678              if ((p == cookie || (p > cookie && (p[-1] == ';' || p[-1] == ' '))) && end - p > 9 &&
679                  !memcmp(p, pat, 9)) {
680                  const char *v = p + 9;
681                  size_t vl = 0;
682                  while (v + vl < end && v[vl] != ';') vl++;
683                  if (ct_eq(v, vl, g_token_hash_hex, 64)) return 1;
684              }
685              const char *semi = memchr(p, ';', (size_t)(end - p));
686              if (!semi) break;
687              p = semi + 1;
688              while (p < end && *p == ' ') p++;
689          }
690      }
```

- **675** `ds_token=` 是 9 个字符，数组给 16 是留余量。
- **678 的第一个条件 `(p == cookie || p[-1] == ';')` 就是"精确挑出键名"**：只有出现在 Cookie 串开头、或者紧跟分号之后的位置，才算一个 cookie 的键。否则 `other_ds_token=xxx` 或者值里恰好含这九个字符，都会误命中。这跟 `header_line` 修的是同一类 bug。
- **681-682** 量出到下一个 `;` 的长度。**注意这里没有跳过 `\r\n`**——因为 `header_line` 的 `clen`（`660`）已经把行的边界算准了，`end` 是这一行的末尾。
- **683** Cookie 通道比的是 **`g_token_hash_hex`（64 位十六进制）**，不是明文令牌。`582` 的注释解释了：Cookie 里种的就是哈希，别处读走 Cookie 也换不回原文。**685-688** 跳到下一个 cookie，跳过 `;` 后的空格。

剩下两条通道（`691-707`）：

- **692-693** `X-Ds-Token` 头通道。这个头是**自定义头**——浏览器对跨源带自定义头的请求必须先发 CORS 预检，而本服务不响应预检，所以这条路对跨源攻击者天然不通。`app.js:38` 的 `TOKEN` 就是这么带的。
- **696-697** query 通道。这里用的是 `strstr(query, "&t=")`，**不是** `query_param`——**这是一处口径不一致**：第 `202` 行的注释明确说要防"`path=X&t=T` 把后续参数拼进路径"，写成 `&t=` 就只认**参数分隔符之后**的 `t=`，而 `696` 单独处理"就在最前面"的 `t=`。**当前用法下这条路径是安全的**（令牌恰好 32 位，`700-703` 取前 32 位必然命中），但它依赖这个约定，`700` 的注释也承认这是"与旧口径一致"的妥协。

#### ⑤ `host_ok`：DNS 重绑定防护（`src/webserver.c:716-727`）

```c
711  /* Host 白名单：只认本机回环名。防 DNS 重绑定——外部域名解析到 127.0.0.1 时浏览器
712   * 会把该域名写进 Host，这里直接挡掉（配合令牌形成两道闸） */
713  static int host_ok(const char *hdr)
714  {
715      size_t hl = 0;
716      const char *h = header_line(hdr, "Host", &hl);
717      if (!h) return 0;
718      if (hl >= 9 && !memcmp(h, "127.0.0.1", 9) && (hl == 9 || h[9] == ':')) return 1;
719      if (hl >= 9 && !memcmp(h, "localhost", 9) && (hl == 9 || h[9] == ':')) return 1;
720      if (hl >= 5 && !memcmp(h, "[::1]", 5) && (hl == 5 || h[5] == ':')) return 1;
721      return 0;
722  }
```

- **711-712** **DNS 重绑定**的攻击流程：攻击者让 `evil.com` 先解析到一个他能控制的服务器，把网页骗过去种下 JS；JS 里再让 `evil.com` 的 DNS 改成 `127.0.0.1`，然后 `fetch("http://evil.com:port/api/purge")`。对浏览器来说这就是**同源请求**，Cookie 照发、CORS 不拦。**服务端唯一的识别手段就是 `Host` 头**——它会写 `evil.com`，不是 `127.0.0.1`。
- **718-720** 三种写法各判一次：`127.0.0.1` / `localhost` / `[::1]`（IPv6 的方括号是 URL 规范要求的）。
- **718 末尾的 `(hl == 9 || h[9] == ':')` 是关键**：必须保证 `127.0.0.1` **之后紧跟端口号或字符串结束**。少了这个判断，`127.0.0.1.evil.com` 会因为前 9 个字符匹配而通过——这是"前缀匹配冒充白名单"的经典漏洞。`hl >= 9` 则是长度前置检查。
- **715-716** 拿不到 `Host` 就直接拒。HTTP/1.1 要求每个请求都有 `Host`（`2203` 的代码只绑 IPv4，所以用不上 HTTP/1.0 那种可以没有 `Host` 的老办法）。

#### ⑥ 三道门在主循环里的落点（`src/webserver.c:2340-2365`）

```c
2320                  /* 闸门一：Host 必须是本机回环名（防 DNS 重绑定——外部域名指到 127.0.0.1 也没用） */
2321                  if (!host_ok(hdr)) {
2322                      send_json(cs, 403, "{\"error\":\"host not allowed\"}");
2323                      free(body);
2324                      xsock_close(cs);
2325                      continue;
2326                  }
2327                  /* 闸门二：全部请求（含静态资源）必须带 token —— 没有令牌连 app.js/style.css 都拿不到，
2328                   * 别人无法通过网页链接白拿界面代码 */
2329                  if (!token_ok(hdr, query)) {
2330                      if (!strcmp(path, "/")) {
2331                          static const char *DENY =
2332                              "<!DOCTYPE html><html lang=\"zh-CN\"><head><meta charset=\"utf-8\">"
2333                              "<title>cmchen Sonar</title></head>"
2334                              "<body style=\"font-family:sans-serif;background:#f8f0dd;color:#2c2416;padding:48px;line-height:1.8\">"
2335                              "<h2>校验失败，请从 cmchen Sonar 自己的窗口进入</h2>"
2336                              "<p>启动窗口里打印了完整地址（含 <code>?t=…</code>），把那一整行复制到浏览器地址栏即可。</p>"
2337                              "</body></html>";
2338                          send_resp_ex(cs, 403, "text/html; charset=utf-8", DENY, strlen(DENY), NULL);
2339                      } else {
2340                          send_json(cs, 403, "{\"error\":\"bad or missing token\"}");
2341                      }
2342                      free(body);
2343                      xsock_close(cs);
2344                      continue;
2345                  }
```

- **2320-2326 闸门一在令牌之前**。顺序有讲究：`Host` 校验只做一次头部解析，比哈希 32 字节便宜得多。让最便宜的拒绝先跑，攻击者刷请求的成本更高。
- **2327-2328 闸门二覆盖静态资源**，注释把理由写全了：不这样的话，任何人只要在本机浏览器里访问 `http://127.0.0.1:端口/app.js` 就能把整个界面源码（即使它是加密内嵌的，服务端会解密发出来）白拿走。这就是 `accept_web.sh` 里的 `static_token_enforced` 那条判据盯的东西。
- **2330-2338** 唯一的特例：`/`（首页）令牌不对时，返回一段**人话 HTML** 而不是 JSON 错误。因为首页是用户唯一会手动敲进地址栏的 URL，返回 `{"error":...}` 会让浏览器显示一团原始 JSON，而用户真正需要知道的是"你得从我程序给的那条地址进来"。这是"给主人看的页面"和"给程序看的接口"的分界。
- **2323 / 2342** 两处 `free(body)` + `xsock_close`：每条拒绝路径都得自己收尾，因为这里的控制流是 `continue` 直接跳到下一轮 accept。漏一处就是一个连接一个 `malloc` 的泄漏。

---

### 9.3 路由与接口清单

`2347-2614` 是一条长长的 `if/else if` 链。**19 条路由**逐条列在这里：

| # | 路由 | 方法 | 实现行 | 干什么 |
|---|---|---|---|---|
| 1 | `/api/disks` | GET | `2347-2350` | `emit_disks` 列出所有卷及容量 |
| 2 | `/api/ping` | GET | `2351-2353` | 心跳，顺便更新 `last_seen` |
| 3 | `/api/bye` | POST | `2354-2356` | 告别信：置 `bye_requested`，主循环下一轮清理退出 |
| 4 | `/api/plan` | GET | `2357-2383` | 只算扫描计划不扫，返回根与排除前缀 |
| 5 | `/api/scan` | POST | `2384-2393` | 提交扫描，`start_scan` 返回 202/409/423/400 |
| 6 | `/api/scan/stop` | POST | `2394-2402` | 置 `stop_req`，线程在帧间收手 |
| 7 | `/api/status` | GET | `2403-2446` | 进度 + 文件流 + 去重两幕计数 |
| 8 | `/api/report` | GET | `2447-2455` | 吐预构建的 JSON 快照 |
| 9 | `/api/list` | GET | `2456-2457` | `handle_list` 目录下钻 |
| 10 | `/api/treemap` | GET | `2458-2459` | `handle_treemap` 空间地图 |
| 11 | `/api/recycle` | GET | `2460-2463` | `emit_recycle` 回收站占用 |
| 12 | `/api/recycle/open` | POST | `2464-2466` | 打开回收站视图 |
| 13 | `/api/trash` | POST | `2467-2495` | 进回收站（走后台作业） |
| 14 | `/api/trash-idle` | POST | `2496-2520` | 只清没被占用的文件 |
| 15 | `/api/purge` | POST | `2521-2552` | **永久删除**，仅绿灯 |
| 16 | `/api/pick-folder` | POST | `2553-2581` | 弹系统"选择文件夹"窗口 |
| 17 | `/api/pick-folder-status` | GET | `2582-2585` | 弹窗结果轮询 |
| 18 | `/api/trash-status` | GET | `2586-2589` | 删除作业状态轮询 |
| 19 | `/api/open` | GET | `2590-2604` | 在资源管理器里打开/定位 |

**接口数一律以代码为准：19 条路由分支。** 本卷上表可以直接对照 `src/webserver.c` 逐行核实；`docs/课程设计报告.md` 3.5 节、`README.md` 的接口枚举、界面里的架构页 `web/index.html:222` 现在写的也都是 **19 个**。（历史遗留：报告 3.1 节与 README 曾分别写"17 个"和数漏 `ping`/`bye`，已按代码统一。）

三条查不到就 404/405 的兜底（`2605-2618`）：`2605` 的 `else if (is_get)` 兜住"所有 `/api/*` 都没匹配上、方法又是 GET"的请求，直接交给 `serve_static` 当静态文件——静态资源的判断完全靠"不是 `/api/` 开头"，不需要一张白名单表；`2612-2613` 方法不认识（比如 `PUT /api/disks`）→ 405。`2606-2610` 是唯一一处种 Cookie 的地方：

```c
2606                      char cookie_hdr[160];
2607                      cookie_hdr[0] = 0;
2608                      if (!strcmp(path, "/") && g_token_set)
2609                          snprintf(cookie_hdr, sizeof cookie_hdr,
2610                                   "Set-Cookie: ds_token=%s; Path=/; HttpOnly; SameSite=Strict\r\n", g_token_hash_hex);
2611                      serve_static(cs, path, cookie_hdr);
```

- **只有 `/` 会种 Cookie**。用户用 `?t=<token>` 进来（`2332` 那个地址），这一次请求过的是 **query 通道**；页面里的 `fetch` 不带 query，所以必须靠这一次响应把 Cookie 种下去，之后全靠 Cookie 通道。种的是**哈希的十六进制**（`683` 比的就是它），配 `HttpOnly`（JS 读不到）和 `SameSite=Strict`（跨站发请求时根本不带）。

---

### 9.4 静态资源与 MIME

#### 安全响应头（`src/webserver.c:1951-1965`）

```c
1931  /* ---------- HTTP 基础 ---------- */
1932  /* 统一的响应头：除业务字段外还带一整套安全头（防嗅探/防嵌套/防越权引用）。
1933   * CSP 里 default-src 'none' —— 页面只允许加载自己这一份资源，外链脚本、外链图片、
1934   * 内联脚本一律不许，等于把"把界面抠下来搬去别处"这条路的成本再抬高一截。 */
1935  static const char *SEC_HEADERS =
1936      "X-Content-Type-Options: nosniff\r\n"
1937      "X-Frame-Options: DENY\r\n"
1938      "Referrer-Policy: no-referrer\r\n"
1939      "Cross-Origin-Resource-Policy: same-origin\r\n"
1940      "Cross-Origin-Opener-Policy: same-origin\r\n"
1941      "Cross-Origin-Embedder-Policy: require-corp\r\n"
1942      "Permissions-Policy: geolocation=(), camera=(), microphone=(), usb=()\r\n"
1943      "Content-Security-Policy: default-src 'none'; img-src 'self' data:; "
1944      "style-src 'self' 'unsafe-inline'; script-src 'self'; connect-src 'self'; "
1945      "base-uri 'none'; form-action 'none'; frame-ancestors 'none'\r\n";
```

- **1936** `nosniff` 禁止浏览器猜 MIME。老版本没这个头时，浏览器可能把一段 JS 当 HTML 执行。**1937** `X-Frame-Options: DENY` 禁止被 iframe 嵌进别人的页面——这是"点击劫持"（clickjacking）的基本防线。
- **1943 `default-src 'none'` 是这套里最狠的一条**：默认**什么都不许加载**，然后逐条开洞。`img-src 'self' data:` 放行本页图片和内联的 data URI；`script-src 'self'` 只许同源脚本——**没有 `unsafe-inline`**，所以页面里不许有内联 `<script>`（这就是 `web/index.html:294-299` 要用六个 `<script src>` 而不是内联脚本的原因）；`connect-src 'self'` 保证页面只能 `fetch` 回环自己。
- **1945** `base-uri 'none'` 挡 `<base>` 标签改写相对路径基准，`form-action 'none'` 挡表单提交外发，`frame-ancestors 'none'` 是 CSP 版的防嵌套（比 `X-Frame-Options` 更彻底）。
- 判定标准在 `accept_web.sh` 的 `security_headers`（`435-439` 行）：它 grep `X-Content-Type-Options: nosniff`、`X-Frame-Options: DENY`、`Content-Security-Policy: default-src 'none'` 三条。

#### `send_resp_ex`：发头 + 分块发体（`src/webserver.c:1967-1989`）

`1949-1955` 是状态码到 reason phrase 的映射表（**只列了实际会用到的码**，其余统一 `"Error"`——reason phrase 不参与任何逻辑，`app.js` 只看状态码和 JSON，少写十几行分支）。`1956-1961` 把状态行 + Content-Type + Content-Length + `Cache-Control: no-store` + `Connection: close` + `SEC_HEADERS` + 额外头拼进 `hdr[1600]` 再 `xnet_send`；**`1958` 的 `Cache-Control: no-store` 是必须的**：页面会展示本机目录结构，缓存下来既不安全也会让"重扫后数字不变"变成玄学。`1962-1968` 的体按 64KB 一块循环发，因为 `xnet_send` 可能只发送一部分就返回（`src/xplat.h:172` 的注释说 `>0=字节数`），`n <= 0` 说明断链就放弃。

**一处诚实标注**：`1961` 没有检查 `snprintf` 是否截断。`hdr` 是 1600 字节、`SEC_HEADERS` 约 480 字节，加上 Content-Type 和 extra（`Set-Cookie` 那条约 130 字节），最坏情况离 1600 还有距离，所以实际不会截断。但这是"算过所以安全"，不是"检查过所以安全"。

#### `serve_static`：解密、发、擦（`src/webserver.c:2006-2073`）

```c
1986  static void serve_static(xsock c, const char *urlpath, const char *set_cookie)
1987  {
1988      if (strstr(urlpath, "..")) { send_json(c, 404, "{\"error\":\"not found\"}"); return; }
1989      if (!strcmp(urlpath, "/") || !strcmp(urlpath, "")) urlpath = "/index.html"; /* 先落位，再判 MIME */
1990      const char *mime = "application/octet-stream";
1991      const char *ext = strrchr(urlpath, '.');
1992      if (ext) {
1993          if (!strcmp(ext, ".html") || !strcmp(ext, ".htm")) mime = "text/html; charset=utf-8";
1994          else if (!strcmp(ext, ".css")) mime = "text/css; charset=utf-8";
1995          else if (!strcmp(ext, ".js")) mime = "text/javascript; charset=utf-8";
1996          else if (!strcmp(ext, ".json")) mime = "application/json; charset=utf-8";
1997          else if (!strcmp(ext, ".png")) mime = "image/png";
1998          else if (!strcmp(ext, ".svg")) mime = "image/svg+xml";
1999          else if (!strcmp(ext, ".ico")) mime = "image/x-icon";
2000          else if (!strcmp(ext, ".woff2")) mime = "font/woff2";
2001      }
```

- **1988** `..` 一票否决。严格说这里应该是逐段判 `..`，但因为**后面根本不按 urlpath 去磁盘上拼路径**（`2005-2022` 内嵌分支先走，`2026` 的磁盘分支只在 `web_dev=1` 时才可能命中，且拼的是 `webroot + urlpath`），所以这条 `..` 主要是防"万一 webroot 配错 + dev 模式"这一种组合。属于便宜的保险。
- **1989 与 1991 的顺序是一个真 bug 的修法**，注释直接写着"**先落位，再判 MIME**"。老版本先判 MIME 再把 `/` 换成 `/index.html`，于是首页拿到的 MIME 是 `application/octet-stream`，**浏览器直接把它当下载文件弹下来**（`docs/课程设计报告.md:828` 记着"静态页 MIME 顺序（首页被当下载）"）。修法就是让"补路径"这一步排在"看扩展名"之前，两行换个位置的事。
- **1993-2000** 逐个扩展名判。**没有查表也没有默认 `text/plain`**——认不出的扩展名一律 `application/octet-stream`，浏览器只会下载它。**这是一个安全取向的默认**：猜错 MIME 的后果（浏览器把数据当脚本执行）比猜错"显示/下载"的后果严重得多。

内嵌优先的主分支（`2002-2022`）：

```c
2002      /* 默认"内嵌资源优先"：exe 里的界面和 exe 里的接口天生是同一版本。
2003       * 老版本是"磁盘 web/ 优先"，于是"旧 exe + 新 web/ 目录"会让页面调一个根本不存在的接口——
2004       * 表现就是按钮点了没反应、或者弹一句莫名其妙的"路径不存在"。要热改网页时用 DS_WEB_DEV=1。 */
2005      if (!g_srv.web_dev) {
2006          for (const WebAsset *a = ds_web_assets; a->path; a++) {
2007              if (!strcmp(a->path, urlpath)) {
2008                  size_t plen = 0;
2009                  unsigned char *plain = ds_web_asset_plain(a, &plen);
2010                  if (!plain) { send_json(c, 503, "{\"error\":\"assets protected\"}"); return; }
2011                  (void)0;
2012                  /* set_cookie 必须一起带上：内嵌分支早返回时漏掉它，首页就拿不到令牌 cookie，
2013                   * 于是页面之后的每个 /api 请求全 403 —— 表现恰好是"报告出不来 / 按钮点了没反应"。
2014                   * （单 exe 分发没有磁盘 web/，走的全是这条路，所以这个漏点把整包都废掉了。） */
2015                  char hdrs[256];
2016                  snprintf(hdrs, sizeof hdrs, "Content-Encoding: gzip\r\n%s", set_cookie ? set_cookie : "");
2017                  send_resp_ex(c, 200, mime, (const char *)plain, plen, hdrs);
2018                  ds_web_asset_wipe(plain, plen);   /* 发完就擦：明文在内存里只活这一个请求 */
2019                  return;
2020              }
2021          }
2022      }
```

- **2002-2004** 这段注释记的是另一个真 bug 的**根因分析**。版本错配的经典表现是"接口 404 / 按钮点了没反应"，因为界面版本和内核版本对不上。以前是磁盘优先，改成内嵌优先后"同一个 exe 里的界面和接口必然同版本"。要热改网页就用 `DS_WEB_DEV=1`（`2166`）。
- **2006** 遍历 `ds_web_assets`（`src/webassets.h:18`，由 `tools/embed_assets.py` 生成）。表尾用 `path == NULL` 收尾，所以判断条件是 `a->path`。
- **2009** `ds_web_asset_plain` 现场解密（`src/webcrypt.h:15`）。**不缓存**——每次请求现解，用完擦。**2010** 解密失败返 503：被调试器时会直接拒绝解密（`webcrypt.c` 每次解密前再查一次），那就连页面都拿不到。**2011** 一个明确标注的 `(void)0`，占位用的——**空实现语句在正式代码里通常不该留**，它存在的唯一理由是"这里原本有个后来被删掉的语句"。
- **2012-2014 的注释描述的是这个项目里最致命的一个漏点**。`serve_static` 有三个返回点（内嵌、磁盘、内嵌兜底），早期只有磁盘那个带上了 `set_cookie`。**单 exe 分发没有磁盘 `web/`，走的全是 `2005-2022` 这条路**，于是首页拿不到 Cookie → 页面里每个 `/api` 请求都 403 → 用户看到的是"报告出不来、按钮点了没反应"。**更糟的是所有接口级验收都是绿的**——因为 `accept_web.sh` 每条请求都手动带 `X-Ds-Token` 头，压根不需要 Cookie。这个 bug 是靠 `accept_web.sh` 的 `iso_cookie_only_auth`（`512-515` 行：只用 Cookie 不带头，必须 200）才暴露的。**"用另一种认证通道再试一次"是发现这类漏洞的通用手法。**
- **2016** `Content-Encoding: gzip` 是必须的：内嵌资源是 `gzip(源文件)` 再加密的，解密出来还是 gzip 字节，不声明这个头浏览器会拿到一堆二进制。同理 `accept_web.sh` 里抓静态页面的 curl 全带 `--compressed`（脚本第 `5` 行的注释解释了）。**2017** 明文指针直接当 `const char*` 发出去，不拷贝。
- **2018** **发完立刻擦**（`ds_web_asset_wipe`＝先擦再释放）。这是"明文在内存里只活一个请求"这句话的落点。

兜底分支（`2023-2053`）走完形：**2026-2038** 磁盘分支是 `fseek/ftell` 拿大小 → `malloc` → `fread` → 发 → `free`，三处错误都显式 `fclose` 后返回（`2031`/`2033`），`2034` 用 `fread` 的**返回值** `rd` 而不是 `sz` 当长度——万一中途读短了，发出去的就是短内容，不会声明一个比实际大的 `Content-Length` 让浏览器等。然后 `2040-2051` 再扫一遍内嵌表（正常情况下到不了这里，因为 `2005-2022` 已经扫过一遍），逻辑与主分支一样、只是把 `set_cookie` 换成固定的 `Content-Encoding`：

```c
2040      /* 内嵌资源：这里发出去的永远是"刚解密出来的明文"，exe 文件里躺着的始终是密文。
2041       * webcrypt 会在被调试时直接拒绝解密（返回 NULL），那就连页面都别想拿到。 */
2047              send_resp_ex(c, 200, mime, (const char *)plain, plen, "Content-Encoding: gzip\r\n");
2048              ds_web_asset_wipe(plain, plen);   /* 兜底分支也要擦：漏一处明文就一直在内存里 */
2052      send_json(c, 404, "{\"error\":\"not found\"}");
```

（以上是同一个 `if` 块里摘出的几行，`2042-2046` 与 `2049-2051` 分别是与主分支 `2005-2022` 完全同构的循环头和 `return`，下文逐行说。）

- **2040-2041 的注释**：这条路径发出去的**永远是刚解出来的明文**，exe 文件里的字节始终是密文。这句话回答了"能不能从 exe 里直接扒出界面"——不能。
- **2048 的注释提醒"兜底分支也要擦"**——**复制粘贴时最容易漏的就是清理动作**，两处都写一遍注释是防这个。**2052** 三种来源都没有 → 404。

---

### 9.5 后台作业与轮询

#### 为什么删除必须挪到线程（`src/webserver.c:311-330`）

```c
306  /* ---------- 删除作业（跑在后台线程上） ----------
307   * 为什么必须挪到线程里：回收站操作是"按文件"的——删一个装了几万个文件的 Temp 目录
308   * 要几十秒。HTTP 服务是单线程顺序处理的，这几十秒里页面连进度都问不到、心跳也发不进，
309   * 用户看到的就是"点了删除之后整个页面死掉了、像没反应"。现在改成：
310   *   提交 → 立刻回 202 → 页面每 0.4 秒问一次 /api/trash-status（显示"已等 N 秒"）→ 出结果。 */
311  typedef struct {
312      volatile int32_t busy;      /* 0=空闲 1=有作业在跑 */
313      volatile int32_t gen;       /* 作业代际：看门狗强拆或新作业提交会 ++；线程收尾时对不上就整批不写
314                                * （防卡死后复活的旧线程把结果写进新作业的状态里） */
315      int kind;                /* 0=整体删 1=只清没被占用的文件 */
316      char path[1200];
317      int code;
318      char msg[300];
319      char holders[400];       /* 删除失败时问出来的"是谁占着"（'\n' 分隔，最多 3 个） */
320      uint64_t moved, bytes, skipped;
321      volatile int32_t started_ms;/* GetTickCount 的 32 位时间戳（回绕安全的差值见 job_elapsed） */
322  } TrashJob;
323  static TrashJob g_tj;
```

- **306-310 这段注释本身就是一个完整的"为什么"论证**：HTTP 服务是**单线程顺序处理**的（`2241` 那个 `for(;;)` 一个连接一个连接来），一个几十秒的同步删除会把整个界面冻住。改成"提交—轮询"之后，删除期间页面依然能刷新进度、能发心跳（`2351-2353`）。
- **312-314 `gen`（代际）是这个模式里最难想到的一环**。设想：作业 A 卡死 → 看门狗（`510-527`）强行把 `busy` 放下 → 用户提交作业 B → 这时 A 的线程突然醒了。它如果直接往 `g_tj.code` 写结果，**就把 A 的结果写进了 B 的状态里**。`gen` 是"第几代作业"的计数器，线程启动时记下自己那代（`350-351`），收尾时对不上就整批不写（`370`）。
- **316 `char path[1200]`** 这个 1199 的长度是 `2475` 那条守卫的依据（见 9.6）。**321** 32 位毫秒时间戳。`xtick32_ms()` 是回绕安全的（`job_elapsed_ms` 用无符号差值算），用 `time_t` 反而不行——`time()` 精度只到秒。

#### `trash_submit`：CAS 占位 + 提交线程（`src/webserver.c:410-430`）

```c
404  /* 提交一个删除作业；有作业在跑就返回 0（调用方回 409） */
405  static int trash_submit(int kind, const char *path)
406  {
407      if (xatomic_cas32(&g_tj.busy, 0, 1) != 0) return 0;
408      xmutex_lock(&g_srv.lock);
409      g_tj.gen++;
410      g_tj.kind = kind;
411      snprintf(g_tj.path, sizeof g_tj.path, "%s", path ? path : "");
412      g_tj.code = -1;
413      g_tj.msg[0] = 0;
414      g_tj.holders[0] = 0;
415      g_tj.moved = g_tj.bytes = g_tj.skipped = 0;
416      xmutex_unlock(&g_srv.lock);
417      xatomic_store32(&g_tj.started_ms, (int32_t)xtick32_ms());
418      XThread *t = xthread_create(trash_thread, NULL);
419      if (!t) {
420          xatomic_store32(&g_tj.busy, 0);
421          return 0;
422      }
423      slot_put(&g_trash_th, t);
424      return 1;
425  }
```

- **407** **CAS（compare-and-swap，原子"比较并交换"）一锤定音**：`busy` 从 0 换到 1 成功就拿到独占权，失败说明已有作业在跑，直接回 0。**这里必须用原子而不是"先读 busy 再判断再写 busy"**——两个请求同时进来时会双双读到 0，双双写 1，然后两个线程同时删。
- **409** `gen++` 放在锁内。这一行的作用是让**所有比这代老的工作线程**在收尾时对不上号、整批丢弃自己的结果。
- **412** `code = -1` 表示"从没跑过"。这个值不能是 0——`0` 是 `DS_TRASH_OK`（`src/trash.h:12`），而 `g_tj` 是零初始化的全局变量，不显式设 -1 的话，"没发生过"会被报成"成功"。同样的坑在 `2161` 的 `web_serve` 里又处理了一次（`g_tj.code = -1;`），`emit_trash_status` 的 `550-554` 也为它单开了一个 `"idle"` 分支。
- **417-423** 起线程。**419-422 是起线程失败的回滚**：线程没起来就必须把 `busy` 放回去，否则这一位永远卡在 1，**所有删除接口从此永远 409，只能重启程序**。**423** `slot_put`（`384-394`）换入新线程并等上一轮退出，避免句柄泄漏。

#### `trash_thread`：跑作业，锁外干活，锁内落账（`src/webserver.c:343-385`）

```c
350      xmutex_lock(&g_srv.lock);
351      my_gen = g_tj.gen;
352      int kind = g_tj.kind;
353      char *path = _strdup(g_tj.path);
354      xmutex_unlock(&g_srv.lock);
355      if (path) {
356          if (kind == 0) r = ds_trash_ex(path, msg, sizeof msg);
357          else if (kind == 1) r = ds_trash_idle(path, &mv, &by, &sk, msg, sizeof msg);
358          else r = ds_purge_ex(path, &mv, &by, msg, sizeof msg);
359          /* 删不掉时补一句"是谁占着"（只查不杀）——用户才知道该关哪个程序 */
360          if (r == DS_TRASH_BUSY || r == DS_TRASH_PARTIAL || r == DS_TRASH_FAIL) {
361              fill_holders(path, hold, sizeof hold);
362          }
363          free(path);
364      } else {
365          snprintf(msg, sizeof msg, "内存不够，作业没跑起来。");
366      }
```

- **350-354 进锁只抄参数**，立刻解锁。**`path` 要 `_strdup` 一份**——出了锁之后 `g_tj.path` 可能被下一个作业覆盖（`411`）。
- **355-358 锁外跑真正的删除**，这几十秒里 `g_srv.lock` 一直是松的，`/api/status`、`/api/trash-status` 都能正常应答。这就是 `docs/课程设计报告.md:302` 那条铁律（"**耗时的活绝不拿着锁干**"）在删除侧的落地。三个 `kind` 对应三个入口：`ds_trash_ex`（整体进回收站）、`ds_trash_idle`（只清没被占用的）、`ds_purge_ex`（永久删除）。
- **359-361** 三种失败码才去问"谁占着"。`fill_holders`（`1388-1411`）在 Windows 上走 Restart Manager，只读查询、绝不结束任何进程。注释里"只查不杀"四个字是产品边界：程序不该替用户决定关掉哪个应用。

```c
367      /* 结果 + busy 在同一段锁里落定：看门狗（也要锁）不可能插在"写完结果"和"放下 busy"
368       * 之间把状态拆开；gen 对不上说明这轮作业已被看门狗强拆过，整批不写、也不碰新作业的 busy。 */
369      xmutex_lock(&g_srv.lock);
370      if (g_tj.gen == my_gen) {
371          g_tj.code = r;
372          snprintf(g_tj.msg, sizeof g_tj.msg, "%s", msg);
373          snprintf(g_tj.holders, sizeof g_tj.holders, "%s", hold);
374          g_tj.moved = mv; g_tj.bytes = by; g_tj.skipped = sk;
375          xatomic_store32(&g_tj.busy, 0);   /* 最后再放行，保证读到的结果已经写完 */
376      }
377      xmutex_unlock(&g_srv.lock);
```

- **367-368 这段注释解释的是一个真实的原子性问题**：如果不把"写结果"和"放下 busy"放进同一段临界区，看门狗（`515` 也要拿同一把锁）可能正好插在两者之间——它看到 `busy` 还是 1、判定超时、于是 `++gen` 覆盖掉刚写好的结果。
- **370** 代际对不上就整批不写，**包括不碰 `busy`**。这一点很关键：此刻 `busy` 可能已经被新作业占着了，乱放会砸掉新作业。
- **375** `busy` 放在**最后**。轮询线程看到 `busy == 0` 时，结果字段一定已经全部写完。

#### 轮询端 `emit_trash_status`（`529-573`）的骨架：`532` 调看门狗（**看门狗挂在轮询路径**上——每次页面问一次状态就顺手检查一次有没有卡死，**没有单独的看门狗线程**，省一个线程，而且"只有页面还在问的时候才需要看门狗"这个前提本来就成立）→ `533` 无锁读 `busy` → `534-541` **锁内把 `code`/`msg`/`holders`/`moved`/`bytes`/`skipped` 全部拷成局部变量、解锁** → `543-555` 锁外拼 JSON。锁内拷、锁外拼是因为拼 JSON 是几十次 `sb_add`，不能拿着锁干（这和 `/api/status` 的 `2406-2445` 是同一个套路）；`543` 的 `elapsed` 只在 `busy` 时算——作业已经结束了还显示"已等 N 秒"是错的。

`550-555` 的状态码分派值得单独抄：

```c
550      /* code=-1=从没跑过作业（零初始化是 0，恰好是 "ok"——不拦下来会把"没发生过"报成成功）；
551       * code=-2=看门狗强拆的卡死作业。其余走统一的枚举名字表。 */
552      if (busy) sb_add(out, "\"running\"");
553      else if (code == -1) sb_add(out, "\"idle\"");
554      else if (code == -2) sb_add(out, "\"stuck\"");
555      else sb_json_str(out, ds_trash_code_name(code));
```

`"running"` 优先于一切（作业在跑，之前的 code 是上一轮的结果）；`-1` 是"从没跑过"；`-2` 是看门狗标的"卡死"。其余交给 `ds_trash_code_name`（`src/trash.h:38`）统一映射。

看门狗本体（`332-336` + `510-527`）：

```c
332  /* 卡死看门狗：删除/选目录线程若 10 分钟都没收尾（shell 卡死、弹窗线程挂了），
333   * 强行把 busy 放掉并 ++gen——否则所有删除接口从此永远 409，只能重启程序。
334   * 旧线程之后真的跑完了也写不进状态（gen 对不上），不会串进新作业。
335   * 10 分钟的量级：README 实测十万文件约十几秒，正常作业远够；只兜"真的挂了"。 */
336  #define JOB_STUCK_MS (10u * 60u * 1000u)
```

```c
515      xmutex_lock(&g_srv.lock);
516      if (xatomic_load32(&g_tj.busy) &&
517          job_elapsed_ms(xatomic_load32(&g_tj.started_ms)) >= JOB_STUCK_MS) {
518          g_tj.code = -2;                       /* 专属代号：前端收到 "stuck" 说人话 */
519          snprintf(g_tj.msg, sizeof g_tj.msg,
520                   "这条作业超过 10 分钟没有完成（多半被系统接口卡住），已放弃等待，可以重新提交。");
521          g_tj.holders[0] = 0;
522          g_tj.moved = g_tj.bytes = g_tj.skipped = 0;
523          g_tj.gen++;                           /* 卡死线程若之后醒来，写不进这里 */
524          xatomic_store32(&g_tj.busy, 0);
525      }
526      xmutex_unlock(&g_srv.lock);
```

- **332-335** 三件事一次说清：防什么（永久 409）、怎么防（放 busy + `++gen`）、为什么 `++gen`（旧线程醒了不串写）。`335` 还给了选 10 分钟的依据（正常作业十几秒）。
- **516-517** 锁内**二次确认**。`512-514` 那次无锁快查只是"可能超时了"的预筛，锁内这次才是判决——两次之间作业可能刚好正常结束了。这叫 double-checked locking。
- **518** 用专属代号 `-2`，前端收到 `"stuck"` 才说人话，而不是笼统的 `"fail"`。**520-522** 状态全部复位（计数清零、holders 清空），不能留上一轮的残留数字。

#### `/api/pick-folder`（`2553-2581`）与 `trash_submit` 完全同构，一样是 `2556` 的 CAS 占位 + `2561-2568` 锁内清场 + `2571-2579` 起线程（起线程失败要回滚 `busy`）。三处值得看：

```c
2554                      /* 弹 Windows 原生"选择文件夹"窗口（本机进程才能做：浏览器拿不到绝对路径） */
2556                      if (xatomic_cas32(&g_pj.busy, 0, 1) != 0) {
2557                          sb_add(&out, "{\"busy\":1,\"error\":\"已经有一个选择窗口开着了，先在那个窗口里选完或取消\"}");
2562                          g_pj.gen++;
2563                          snprintf(g_pj.start, sizeof g_pj.start, "%s", startj ? startj : "");
2564                          free(g_pj.path);
2565                          g_pj.path = NULL;
2579                              send_json_sb(cs, 202, &out);
```

（以上是 `2553-2581` 里摘出的几行，中间 `2558-2561`/`2566-2578` 是与 `trash_submit` 同构的报错回滚、清场和起线程。）

- **2554** 为什么必须本机进程做：浏览器的文件选择器出于安全只给 `<input type=file>` 一个**假路径**和一个 `FileList`，网页拿不到 `D:\Projects` 这种绝对路径。而自定义扫描需要真实的绝对路径作为根。
- **2556** 错误信息也是人话（"先在那个窗口里选完或取消"），不是 `{"error":"busy"}`。
- **2564-2565** 提交新作业前**释放上一次的 `path`**。`PickJob.path` 是 malloc 的（`436` 行的字段注释写明了"malloc；下一次作业时释放"），不释放就是每弹一次漏一次。**2560/2570** 的 `startj` 则是锁外取、锁内拷、锁外 free，顺序不能乱。

`pick_thread`（`441-465`）与 `trash_thread` 同构：进锁抄 `my_gen`、**锁外**调 `ds_pick_dir`（`452`，弹窗期间锁是松的）、再进锁比对代际。两处差异值得一提：

- **452** `g_pj.start` 是**在锁外无锁读**的。这在当前代码里安全，因为 `start` 只在提交时被写（`2563`，锁内），而弹窗期间不会有第二个提交（`2556` 的 CAS 已经挡住了）。但严格说这是一处**依赖"忙时不会有第二个写者"的隐式约定**——如果哪天加了别的写 `start` 的路径，就成竞态了。
- **461** 代际对不上时**必须 free 掉这份结果**（`else` 分支的 `free(out)`）。对照 `trash_thread` 的 `370` 那种"整批不写"就够了，因为 `TrashJob` 里没有堆指针；`PickJob.path` 是堆指针，不 free 就是泄漏。

---

### 9.6 守卫链：绝对化 → 在扫描根内 → 在树里找得到 → 扫描就绪

这一节是整个文件的安全核心。**任何"用户给一个路径、程序拿它去动手"的接口都必须过这四关**，而这四关在 `/api/list`、`/api/treemap`、`/api/trash`、`/api/trash-idle`、`/api/purge`、`/api/open` 里是**同一套顺序**。

#### 第 0 关：`abs_path` 绝对化（`src/webserver.c:242-246`）

```c
237  static char *abs_path(const char *utf8)
238  {
239      if (!utf8) return NULL;          /* 兜底：调用方漏判空别再让 strlen(NULL) 把程序带走 */
240      return xpath_abs(utf8);
241  }
```

- **239** 一行兜底。`abs_path` 有 20 多个调用点，其中有几处上游已经判过空了；这里再加一道，是为了让"调用方漏判"不至于变成 `strlen(NULL)` 崩溃。
- 为什么**绝对化排第一**：树里存的全是绝对路径（`scan_abspath`），拿相对路径 `build/x` 去比一定比不中。症状是"明明是绿灯却说不属于绿灯"（`tier_of_path` 的 `1301-1302` 注释记了这个）。

#### 第 1 关：`under_scanned_root` 在扫描根内（`src/webserver.c:2075-2105`）

```c
2055  static int under_scanned_root(const char *path_utf8, int allow_root)
2056  {
2057      char *abs = abs_path(path_utf8);
2058      if (!abs) return 0;
2059      {
2060          /* 与删除端 trash.c 的 normalize 对齐：尾空格/Tab 先剥掉。
2061           * 不剥的话 "…\子目录\..␠"（结尾一个空格）会以"不等于根"通过此检查，
2062           * 而执行端剥完空格再归一化就落回父目录/扫描根本身——检查与执行必须看到同一条路径。 */
2063          size_t al = strlen(abs);
2064          while (al > 0 && (abs[al - 1] == ' ' || abs[al - 1] == '\t')) abs[--al] = 0;
2065      }
2066      char *low = lower_slash(abs);
2067      free(abs);
2068      if (!low) return 0;
2069      size_t pl = strlen(low);
2070      while (pl > 1 && low[pl - 1] == '/') low[--pl] = 0; /* 剥尾斜杠："C:/" 不再冒充子路径 */
2071      int ok = 0;
2072      for (int r = 0; r < g_srv.nscanners && !ok; r++) {
2073          char *rootlow = lower_slash(scan_abspath(g_srv.scanners[r])); /* 根也归一化，防盘符大小写差 */
2074          if (!rootlow) continue;
2075          size_t l = strlen(rootlow);
2076          while (l > 1 && rootlow[l - 1] == '/') l--;
2077          /* 删除类（allow_root=0）不允许等于根整棵；浏览类（=1）允许停在根上。
2078             low 已剥尾斜杠：low[l]==0 即等于根本身，仅子路径（low[l]=='/'）才对删除类放行 */
2079          if (strncmp(low, rootlow, l) == 0 && (low[l] == '/' || low[l] == 0)
2080              && (allow_root || low[l] == '/')) ok = 1;
2081          free(rootlow);
2082      }
2083      free(low);
2084      return ok;
2085  }
```

- **2060-2064 是这一关最要紧的 5 行，也是安全扫描（7.17 第 5 条"尾空白规整对齐"）改出来的**。原理叫**"校验与执行必须看到同一条路径"**：Windows 的路径解析会**自动剥掉结尾的空格和 Tab**，所以 `D:\扫描根\子目录\.. `（末尾一个空格）在校验这头看到的是"一个结尾带空格的怪路径"（不等于根 → 放行），在执行那头（`trash.c` 的 `normalize`）剥掉空格后就变成 `D:\扫描根`——**整棵扫描根被删掉了**。这正是 `accept_web.sh` 里 `trash_drive_root_refused`（`463-467` 行）那条判据要防的场景。
- **2066** `lower_slash`（`225-236`）把 `\` 换成 `/` 并转小写。Windows 路径大小写不敏感，`d:\Foo` 和 `D:\foo` 是同一个目录，不归一化就比不中。
- **2070 / 2076** 剥尾斜杠。`C:/` 剥成 `C:`——**这一行是 `trash_drive_root_refused` 能过的直接原因**：`allow_root=0` 时 `low[l] == 0`（正好等于根）不被放行。
- **2079** `strncmp(low, rootlow, l) == 0` 是前缀比较，**紧接着的 `(low[l] == '/' || low[l] == 0)` 才是段边界检查**。少了它，`D:\扫描根2` 会因为以 `D:\扫描根` 开头而被放行——**这是"前缀匹配冒充子路径"的漏洞，形状和 `host_ok` 那个一模一样**。这个 `... || low[l] == 0 && (allow_root || low[l] == '/')` 的双条件写得有点绕，拆成"前缀对上"+"边界对得上"+"策略允许"三件事读会更顺，但它确实是把三件事压进了一个 `if`。
- **`allow_root` 参数是"浏览"和"删除"的分水岭**：`handle_list`/`handle_treemap` 传 1（可以停在根上，因为浏览根目录是正常操作），`trash`/`trash-idle`/`purge`/`open` 传 0（不许等于根，因为"删掉整个 D:" 是清理工具不该有的权限）。

#### 第 2 关：`find_node_by_abs` 在树里找得到（`src/webserver.c:1336-1379`）

`find_node_by_abs`（`1320-1363`）：`1323-1331` 两侧都 `lower_slash` 归一化、做根前缀比较**并带段边界检查**（`low[rl] == '/' || low[rl] == 0`）；`1332-1336` 从根节点起步、跳过根后面的斜杠；`1337-1357` **逐段下行**——按 `/` 切出段名，扫当前节点的孩子-兄弟链表找同名且等长的名字（`1343` 先比长度，`1345-1350` 再逐字符折叠大小写比）。这跟 `under_scanned_root:2079` 是同一道段边界检查——**同一个漏洞形状在文件里出现了两次，所以同样的一道检查也必须写两次**。

- **1336-1357 逐段下行**而不是 `strstr` 找子串。这一层做的是"树上真的存在这条路径吗"——一个不存在于扫描结果里的路径（比如扫描之后才被创建的文件）会被这里挡下，返回 404。
- `1345-1350` 的手写大小写折叠**在文件里出现了三处**（`header_line:649-654` / `ci_contains:1094-1096` / 这里），因为 C 标准库没有跨平台的"大小写无关字符串比较"。
- **1341** `c >= 0` 而不是 `c != -1`，因为孩子-兄弟表示法里 `-1` 就是"没有"（`src/scan.h` 的 `Node.first_child` 约定）。

#### 第 3 关：`handle_list` 的四关（`src/webserver.c:1461-1505`）

```c
1445  /* GET /api/list?path=…：目录下钻——返回某已扫目录的子项（按大小降序，最多 100） */
1446  static void handle_list(xsock c, const char *query)
1447  {
1448      SB out; out.buf = NULL; out.len = out.cap = 0;
1449      char *pdec = query_param(query, "path");
1450      if (!pdec || !pdec[0]) {
1451          sb_add(&out, "{\"error\":\"missing path\"}");
1452          send_json_sb(c, 400, &out);
1453          free(pdec);
1454          return;
1455      }
1456      {
1457          char *abs = abs_path(pdec); /* 树里存的是绝对路径：先绝对化再匹配/回显 */
1458          if (!abs) { sb_add(&out, "{\"error\":\"bad path\"}"); send_json_sb(c, 400, &out); free(pdec); return; }
1459          free(pdec);
1460          pdec = abs;
1461      }
1462      /* 扫描未就绪时不许进树：分帧推进的扫描线程会无锁扩容/搬移节点数组，读正在长大的树必炸。
1463       * 锁内查一眼 ready 即把门钉死（ready 之后树稳定；新扫描只可能从本线程发起，不会脚下释放）。 */
1464      xmutex_lock(&g_srv.lock);
1465      int tree_ready = !g_srv.scanning && g_srv.nscanners > 0 && !strcmp(g_srv.phase, "ready");
1466      xmutex_unlock(&g_srv.lock);
1467      if (!tree_ready) {
1468          sb_add(&out, "{\"error\":\"scan not ready\"}");
1469          send_json_sb(c, 409, &out);
1470          free(pdec);
1471          return;
1472      }
1473      if (!under_scanned_root(pdec, 1)) {
1474          sb_add(&out, "{\"error\":\"path not under scanned roots\"}");
1475          send_json_sb(c, 400, &out);
1476          free(pdec);
1477          return;
1478      }
1479      const Scanner *hit = NULL;
1480      int node = -1;
1481      for (int r = 0; r < g_srv.nscanners && !hit; r++) {
1482          if (find_node_by_abs(g_srv.scanners[r], pdec, &node)) hit = g_srv.scanners[r];
1483      }
1484      if (!hit) {
1485          sb_add(&out, "{\"error\":\"path not in scanned tree\"}");
1486          send_json_sb(c, 404, &out);
1487          free(pdec);
1488          return;
1489      }
```

逐关说：

- **1449-1455 关 0a**：参数缺失/为空 → 400。`free(pdec)` 写在 `return` 前面——这一段全是"判一次、报一次、free、return"的重复结构（`1453`、`1470`、`1476`、`1487` 四处），**不是样板代码，每一处的状态码和消息都不同**。
- **1456-1461 关 0b：绝对化**。`1459` 是单行版本（三个语句挤一行），和上面四行版本风格不一致——纯粹是历史遗留，不影响正确ness。
- **1462-1472 关 4：扫描就绪闸门**。注释解释了机理：分帧推进的扫描线程会 `realloc` 节点数组，读正在长大的树必炸。**这道闸门也是安全扫描（7.17 第 5 条"`/api/list`、`/api/treemap` 加就绪闸门"）加的**——在它之前，扫描进行中点"下钻"就是一次 use-after-free。三个条件缺一不可：`!scanning`（没在扫）、`nscanners > 0`（至少有一棵树）、`phase=="ready"`（真的走完了）。返回 409（Conflict）而不是 400，因为"现在不行，等会儿"是资源状态问题。
- **1473-1478 关 1：在扫描根内**，`allow_root=1`（浏览类）。**1479-1489 关 2：在树里找得到**。**多根扫描时逐棵树试**（`1481`），第一个命中就用。找不到 → 404。

后面的输出部分（`1490-1539`）值得挑两行看：

```c
1500      for (int a = 1; a < nk; a++) { /* 插入排序按 size 降序 */
1501          Kid key = kids[a];
1502          int b = a - 1;
1503          while (b >= 0 && kids[b].size < key.size) { kids[b + 1] = kids[b]; b--; }
1504          kids[b + 1] = key;
1505      }
```

- **1517-1522** 插入排序而不是 `qsort`（`handle_list` 给目录子项按 size 降序排；`handle_treemap` 在 `:1631-1636` 逐行同构）。一个目录下的子项数量很少（几十到几百），插入排序在这个规模比 `qsort` 快（没有函数指针的间接调用），而且**稳定**——同样大小的项保持扫描顺序，用户看到的大目录列表不会每次刷新都换个顺序。这在 UI 上是有意义的。**注意这与重复组成员路径的排序（`handle_report` 里的那处）是两回事**：子项排 size 降序、插入排序划算；成员路径排字典序、要按路径分组输出，所以那处用 `qsort`。
- **1533** `int emit = nk < 100 ? nk : 100;`——子项最多回 100 个。这是接口层的分页替代方案：一个放了几千个文件的目录，JSON 不会膨胀到几 MB。`1514` 同时把真实的 `total_children` 带出去，前端就知道"还有更多"。

#### `handle_treemap`：同一套守卫链（`src/webserver.c:1558-1614`）

`1546-1589` 与 `handle_list` 的 `1446-1489` **是逐行同构的**（注释里也写了"守卫链与 handle_list 完全一致"），只有 `1585` 的 404 消息也一样。四关的顺序、状态码、消息全部相同——**这是刻意的重复而不是偷懒**：两处各写一遍反而比抽成一个函数更好，因为一旦有人改了守卫链的顺序，另一处不会跟着变，判据会立刻发现不一致。

差异在 `n` 参数（`1590-1598`）和布局重排。**1595** 的 `if (v >= 2) n = (int)(v > TM_MAX_N ? TM_MAX_N : v);` 下限 2（一个块铺满画布没什么意义）、上限 64——**上下限都夹住**，防止前端传 `n=999999` 让服务端给一个巨大目录分配一百万个 `TMItem`。

合并重排循环（`src/webserver.c:1652-1688`）是整个接口层最"有想法"的一段：

```c
1652      /* 整数取整会把极小的块挤成 0 像素（经典 squarified 的已知性质，tests/test_treemap.c 的
1653       * --bad 里也标了"几何长尾不收敛于 <2"）。接口层的规矩：宁可少画几个，也不让任何真有字节的
1654       * 块画不出来——查出来谁被挤成 0 面积，就把最小的那些并进"其余"重排。 */
1655  /* 循环多跑一轮（attempt == TM_MERGE_TRIES）：次数用尽时，上面刚按最后一次
1656         * 合并好的 keep 落了一版布局——之前在这里直接 break，最后一次收缩只改了
1657         * 账面（keep）没落到矩形上，真有字节的块可能画成 0 面积。现在"8 次内收敛"
1658         * 是余量不是承诺，"用尽也完整可画"才是承诺。 */
1659        for (int attempt = 0; attempt <= TM_MERGE_TRIES; attempt++) {
...
1672            tm_squarify(items, cnt, canvas);     /* 只在参数非法时返回非 0；上面已夹好参数 */
1673            if (attempt == TM_MERGE_TRIES) break;   /* 用尽：上面这份布局定稿，够画 */
1674            int shrink_to = -1;
1675          for (int i = 0; i < cnt; i++) {
1676              if (items[i].rect.w > 0 && items[i].rect.h > 0) continue;   /* 看得见 */
1677              if (outs[i].agg) {
1678                  /* "其余"桶被挤没：只有它自己够大（≥1%）才值得再并一个真实块进来腾地方。
1679                   * 几个字节的碎屑桶挤没了就算了——真实块一个都不许给它让位
1680                   * （曾经反着来：6 字节的桶把 17.6% 的文件夹挤进了"其余"，那是错的）。 */
1681                  if (nd->size > 0 && agg_size * 100 >= nd->size) shrink_to = keep - 1;
1682              } else if (outs[i].size > 0) shrink_to = i;                 /* 真有字节却画不出来 → 从它开始并 */
1683          }
1684          if (shrink_to < 0) break;            /* 都看得见 → 定稿 */
1685          if (shrink_to < 1) shrink_to = 1;    /* 至少留最大的那一块（一块独占画布，必然可见） */
1686          if (shrink_to >= keep) break;        /* 不能再并了（正常到不了这里） */
1687          keep = shrink_to;
1688      }
```

（`1659-1672` 每轮做的事同构：把 `keep` 个最大项加上一个"其余"聚合块重新填进 `items`，`1670` 那句注释 `size=0 由 tm_squarify 内部按 1 兜底` 说明为什么这里不做 `if (size==0) size=1` 的预处理——布局函数自己管了，接口层不重复实现。）

- **1652-1654** 摆清了问题：squarified 布局在**几何长尾分布**（一个巨大项 + 几百个极小项）下，整数取整会让极小的块算出 0×0 的矩形——**这些块有字节，但用户看不见**。这是一个"数据在、但用户不知道"的诚实性问题。
- **1659 与 1673 是 v2.3.2 补发收的一处尾**：循环条件是 `attempt <= TM_MERGE_TRIES`、且满次数的 `break` 排在复查之前——每轮先按当前 `keep` 落一版布局，次数用尽也不改账面、也不掉矩形（改之前最后一次收缩只改了 `keep` 没落图，真有字节的块可能 0 面积）。"8 次内收敛"是余量，"用尽也完整可画"才是承诺。
- **1680 的注释记着一个反过的设计**：曾经是"碎屑桶被挤没了就挤掉一个真实块给它让位"，结果是**一个 6 字节的碎屑把 17.6% 的文件夹挤进了"其余"桶**。正确的优先级是反的：碎屑可以看不见（它进"其余"，面积还在），真实块一个都不许让位。**1681** 只有"其余"桶自己占比 ≥1% 时才值得让位——6 字节的桶不值得牺牲任何真实块。
- **1685** `shrink_to` 至少为 1，保证最大的那一块永远保留（它独占画布，必然可见）。**1686-1687** 否则把 `keep` 调小再排一次，最多试 `TM_MERGE_TRIES=8` 次。
- 对应判据在 `tools/test_treemap_api.py`：好响应零失败、六种坏响应全被抓，包括"有字节却 0 面积"和"谎报聚合块"（`accept_web.sh:634-644` 的 `treemap_api` / `treemap_selftest`）。

#### `/api/purge` 的绿灯二次把关（`src/webserver.c:2541-2572`）

```c
2521                  } else if (!strcmp(path, "/api/purge") && is_post) {
2522                      /* 永久删除：唯一一条不进回收站的路，用户要求只在"绿灯项"上开放。
2523                       * 白名单在服务端算（tier_of_path）——前端藏按钮只是礼貌，
2524                       * 真正的闸门必须在这儿，否则任何拿到令牌的人都能提一个任意路径来永久删。 */
2525                      char *pathj = json_get_string(body, "path");
2526                      SB out; out.buf = NULL; out.len = out.cap = 0;
2527                      if (!pathj || !pathj[0]) {
2528                          sb_add(&out, "{\"code\":\"badpath\",\"error\":\"没指定路径\"}");
2529                          send_json_sb(cs, 400, &out);
2530                      } else if (strlen(pathj) >= sizeof g_tj.path - 1) {
2531                          sb_add(&out, "{\"code\":\"badpath\",\"error\":\"路径过长，超出处理上限\"}");
2532                          send_json_sb(cs, 400, &out);
2533                      } else if (strcmp(g_srv.phase, "ready") != 0 || g_srv.nscanners == 0) {
2534                          sb_add(&out, "{\"code\":\"noready\",\"error\":\"先扫一次再删\"}");
2535                          send_json_sb(cs, 409, &out);
2536                      } else if (!under_scanned_root(pathj, 0)) {
2537                          sb_add(&out, "{\"code\":\"outside\",\"error\":\"这个路径不在本次扫描范围内\"}");
2538                          send_json_sb(cs, 400, &out);
2539                      } else if (ci_contains(pathj, "$recycle.bin")) {
2540                          sb_add(&out, "{\"code\":\"inrecycle\",\"error\":\"这是回收站里的内容，不能在页面里再删一次\"}");
2541                          send_json_sb(cs, 400, &out);
2542                      } else if (tier_of_path(pathj) != TIER_GREEN) {
2543                          sb_add(&out, "{\"code\":\"notgreen\",\"error\":\"只有绿灯（可再生的缓存/临时文件）才开放永久删除；这一项不属于绿灯，请走「移到回收站」。\"}");
2544                          send_json_sb(cs, 403, &out);
2545                      } else if (!trash_submit(2, pathj)) {
2546                          sb_add(&out, "{\"code\":\"busy_job\",\"error\":\"上一条删除还在进行中，等它跑完再试\"}");
2547                          send_json_sb(cs, 409, &out);
2548                      } else {
2549                          sb_add(&out, "{\"started\":1}");
2550                          send_json_sb(cs, 202, &out);
2551                      }
```

**这是全文件关卡最密的一段，一共有 6 道**，逐条：

1. **2527-2529** 路径为空 → 400 `badpath`。
2. **2530-2532 长度闸门**（安全扫描加的，"校验≠执行的 1199 字节截断"）。`g_tj.path` 是 `char[1200]`，`trash_submit` 用 `snprintf` 拷（`411`）。如果不做长度检查，一个 5000 字符的路径**校验时用的是完整串**（`under_scanned_root` 看到的是完整路径），**执行时用的是截断到 1199 字节的串**——两者可以指向完全不同的目录。这道检查在 `trash`（`2475`）、`trash-idle`（`2504`）、`purge`（`2530`）里**逐字重复了三遍**。**同一段注释只写在 `/api/trash` 的 `2476-2477` 里**，`purge` 和 `trash-idle` 没再抄一遍——新写的代码要自己重新想清楚"校验和执行看到的是不是同一条路径"，不能因为隔壁写过就假定它成立。
3. **2533-2535** 扫描没 ready → 409 `noready`。
4. **2536-2538** 不在扫描根内 → 400 `outside`（`allow_root=0`，不许删整棵根）。
5. **2539-2541** 路径里含 `$recycle.bin` → 拒绝。**为什么**：回收站里的东西已经被删过一次了，再永久删一次等于绕过回收站的可还原性；而更实际的原因是 `accept_web.sh` 的 `recycle_not_classified`（`364-377`）和 `recycle_tree_skipped`（`600-631`）——用户看到"删了重扫还在"就是因为回收站内容被重新归类进绿灯。`ci_contains`（`1086-1102`）是不分配的 ASCII 大小写不敏感子串查找。
6. **2542-2544 绿灯二次把关** → 403 `notgreen`。**`2523-2524` 的注释是这一段的设计要点**：前端藏按钮只是礼貌，真正的闸门必须在服务端——否则任何拿到令牌的人（令牌会出现在日志、URL、进程内存里）都能直接 `curl` 一个任意路径来永久删除。**这个"前端不算安全边界"的认识是整个守卫链存在的理由。**

`/api/trash`（`2467-2495`）和 `/api/trash-idle`（`2496-2520`）的结构与 `purge` 几乎一样，只是**少两道**（没有 `$recycle.bin` 检查、没有绿灯检查）——进回收站是可还原的，风险低一档，所以不需要那么严。它们的响应带一个 `"code"` 字段（`2473`/`2481`/`2484`/`2487`），前端据此分流：`gone` 说"这条已经不用删了"，`busy` 说"被占用"，`norecycle` 说"这个盘没有回收站"。这比统一弹"失败了"有用得多（`2468-2469` 的注释）。

`tier_of_path`（`1299-1318`）是第 6 关的实现：`1303` 先绝对化，`1306-1315` 逐棵树试 `find_node_by_abs`，命中就 `1309` 把绝对路径换回**相对路径**交给 `rules_tier_for_path`，然后 `1314` 的 `break` 命中即止。一棵树都没命中就返回 `TIER_NONE`（"不在任何灯里"）→ `purge` 的第 6 关不通过 → 403。**默认拒绝**。

- `1297-1298` 那句注释——**"'可不可删'必须由扫描结果说了算，不能信前端传来的东西"**——是整个安全模型的一句话总结。灯的分档是 `rules.c` 按相对路径判的，所以要先绝对化、再换回相对路径，前端传什么 tier 都不作数。
- `1301-1302` 的注释解释了为什么绝对化必须排最前："拿 `build/x` 这种相对路径来比一定比不中（表现就是'明明是绿灯却说不属于绿灯'）"。

对应判据是 `accept_web.sh` 的 `purge_non_green_refused`（`351-353`）：拿一个普通目录 `plain_dir` 请求 purge，**必须 403 且文件还在**。

---

### 9.7 扫描生命周期：为什么状态写入都在锁内

这一块不属于用户点名的"关键函数"，但它是守卫链能成立的前提，三句话说清。`scan_thread`（`847-999`）跑在独立线程里。

**分帧推进 + 批间隙写状态**（`901-914`）：`902` 每帧检查一次停止要求（帧边界是天然的检查点，`scan.c` 内部每个目录枚举/文件读取循环都会看这个标志）；`903` 一帧最多 40ms，这是"扫描线程不会霸占 CPU 太久"的保证；`906-907` 的 `scan_progress`/`scan_recent` 读的是扫描器自己的状态、不经过共享变量，所以跑在锁外，只有 `908-913` 改 `g_srv` 的那几行在锁内。**这就是 `docs/课程设计报告.md:302` 那条铁律（"锁只护改数据的一瞬间"）的落地。**

**去重阶段整体锁外**（`972-990`）：`973-975` 的注释对应的是同一个文档里记的那个真坑——**老版 `dup_run` 持着全局锁跑完整个去重，`/api/status` 被堵死，界面停摆**（提交 `94b8844`）。修法是"逐盘发布结果到锁外"：现在整个 `dup_run_all` 调用（`979`）都在锁外，跑完才在 `983-988` 一次性把结果挂上去，**去重的进度靠 `dedup.c` 自己的原子计数对外报**（`dup_progress_get`，`2421-2429` 调用），不经过 `g_srv.lock`。`979-982` 返回 0 表示"被停止或异常"，**半截结果整体作废**——`dedup.h:26-29` 的注释解释了原因：半途中断的哈希可能不完整，交出去就是"可疑的重复文件"，宁可全丢。

**发布 ready 前最后看一眼停止标志**（`796-815`）：`796-797` 的注释写明报告构建（`report_build_locked`，`1745-1927`，要遍历整棵树）要花几秒，用户可能在这中间点了"停止"，所以**在锁内再看一次 `stop_req`**——不这么做的话，用户点了停止，结果报告又冒出来了。`808` 是缓存的**所有权移交**：`cache->buf` 直接变成 `g_srv.report_cache`，之后由 `free_results_locked`（`744-745`）释放，这样 `/api/report`（`2447-2455`）只要 `strdup` 一份发出去，不用重新构建。

---

### 9.8 边界与坑

**这个文件不做什么**：

- **不做并发应答**。一个连接一个连接顺序处理（`2241` 的 `for(;;)`）。删除、扫描、去重这些耗时活全在别的线程，主线程只做"收报文 + 拼 JSON + 发"。这是整个架构的取舍：换来的是"没有任何请求处理路径会互相阻塞"，代价是**一个慢客户端会拖住所有人**。`2266` 设了 30 秒 IO 超时、`2263` 的 accept 超时只有 300ms，就是为了不让一个死连接卡住服务。
- **不做 TLS**。只绑 `127.0.0.1`（`2201`），网络栈里根本没有外部流量。**不做 Range 请求、不做 HEAD、不做多部分表单**——`Content-Length` 之外的所有传输编码都不认。
- **JSON 只出不进（浅层）**：只支持"扁平对象里取字符串/布尔值"（`json_get_string` / `json_get_bool`），不支持嵌套对象、数组、数字。前端发的 body 永远只有 `{"path": "..."}` 这种形状，所以够用。**这是个明确的能力边界**，不是疏忽。

**会退化的输入**：

- **`Content-Length` 只认首字母大小写两种**（`2284-2285`）。全大写的头名会让 body 读成空 → 400。失败安全，但错误信息误导。
- **`under_scanned_root` 对每个扫描根做一次线性扫描**（`2072` 的循环）。全盘扫描有 3-5 块盘就是 3-5 次 `lower_slash` + 比较，可接受。
- **`probe_walk` 和 `dir_tier_walk` 都有 2 万节点的预算**（`1402` / `1702`）。超出预算时 `dir_tier_walk` 会在字段里标 `"approx":1`（`1705`）——**预算用完就如实标"大致"，而不是假装精确**。这是这个文件里一以贯之的原则。
- **`emit_tiers_locked` 的 top 子项只出前 10 个**（`TIER_TOP_SUBS`，`1143`/`1263`），其余合并成 `more_places`/`more_size`（`1281-1282`）。`TIER_MAX_ITEMS`（`40` 行）定义了但**代码里没用到**（grep 只在定义处命中），是一处遗留。
- **去重组最多输出 50 组**（`DUP_MAX_ITEMS=50`，`1879`），但 `dup_waste` 总量是**全量算的**（`1877-1878` 在 `if` 外面）——所以"可省合计"是准的，只是明细被截断了。

**依赖平台差异的地方**：`2284-2287` 头部解析、`31-34` 的函数名别名、`2205-2209` 的 `getsockname` 第三参类型。这三处是 `webserver.c` 里全部的 `#ifdef _WIN32`。

**一处备着但没用的**：`1951` 的 reason phrase 表里有 `410 Gone`，但代码里**没有任何地方返回 410**。`2468-2469` 的注释说"gone 走'这条已经不用删了'的温和提示"，实现方式是把 gone 放在**异步作业结果**里（`461` 的 `trash_gone_code` 判的是作业 code 而不是 HTTP 码），HTTP 层一律回 202。

---

### 9.9 哪些判据盯着它

`tools/accept_web.sh`（657 行，61 条断言）与 `tools/smoke_js.js`（177 行，16 条断言）里盯着本文件的：

| 判据/脚本 | 位置（`tools/accept_web.sh`） | 盯的是什么 |
|---|---|---|
| `serve_up` / `token_issued` | `64-77` | `SERVE` 行打出端口和 `?t=`（`2215-2220`，靠 `DS_SERVE_PRINT_TOKEN=1`） |
| `token_enforced` | `423-424` | 无令牌打 `/api/status` 必须 403（`2329-2345`） |
| `static_token_enforced` | `427-428` | 无令牌连 `/favicon.png` 都必须 403——静态资源也过令牌闸 |
| `host_rebinding_blocked` | `431-432` | 带正确令牌但 `Host: evil.example.com` 必须 403（`host_ok`） |
| `security_headers` | `435-439` | grep `nosniff` / `X-Frame-Options: DENY` / `CSP: default-src 'none'`（`SEC_HEADERS`） |
| `iso_cookie_set` / `iso_cookie_only_auth` | `511-515` | 单 exe 分发（无磁盘 `web/`）时首页必须发 `Set-Cookie`，且**只带 Cookie 不带头**打 `/api/status` 必须 200——专盯 `2012-2014` 那个漏点 |
| `iso_index/style/app/pure/brand/favicon_roundtrip` | `494-507` | 解出来的内嵌资源必须与 `web/` 源文件**字节相同**（`2009`+`2017`） |
| `html_three_lights` / `html_three_fields` / `html_three_modes` / `html_dark_mode` / `html_app_js` | `93-103` | 首页与静态资源能正常取到（`serve_static` 的 MIME 与 gzip 声明） |
| `nav_panels` | `107-130` | 目录栏与栏目一一对应、无孤儿栏目 |
| `disks_ok` | `133-140` | `/api/disks` ≥1 块盘且字段齐全（`emit_disks`） |
| `plan_api_quick` / `plan_api_full` / `plan_skips_recycle` | `143-206` | `/api/plan` 的根、排除前缀、跳过回收站 |
| `scan_ready` / `skipdup_ready` | `209-217`、`406-413` | `/api/scan` 提交后 `/api/status` 的 `phase` 能到 `ready` |
| `report_ok` | `220-235` | 三灯都有项、四段人话全非空、topk ≥1 |
| `dup_offline_field` | `239-247` | 报告与 `/api/status` 各带一份 `dup_offline`（`1915`、`2417`） |
| `tier_paths_all_real` | `251-273` | 三灯里每个位置**磁盘上真实存在**且**能 `/api/list` 下钻成功**——`handle_list` 守卫链的端到端验证 |
| `no_substring_misjudge` | `277-286` | `template` 不许被误判进灯（规则要卡段边界） |
| `trash_api_202` / `trash_job_ok` / `trash_gone` | `291-295` | 提交 202 → 轮询 `wait_job` → code=ok → 文件原位消失（后台作业模式） |
| `trash_outside_rejected` | `296-297` | 扫描范围外的路径必须 400（`under_scanned_root`） |
| `trash_drive_root_refused` | `463-467` | 删 `D:/` 必须 400（`allow_root=0` + 剥尾斜杠） |
| `trash_gone_202` / `trash_gone_code` | `457-461` | 删不存在的路径 → 202 → 作业 code=`gone`（不是 500） |
| `holder_named` | `303-333` | 独占锁锁住的文件删不掉时 `code=busy` 且 `holders` 里要指出占用者（`fill_holders`，Windows 专属） |
| `idle_api_202` / `idle_job_ok` / `idle_moved_all` / `idle_files_gone` | `337-347` | `trash-idle` 只清没被占用的文件 |
| `purge_non_green_refused` / `purge_non_green_intact` | `351-353` | **非绿灯 purge 必须 403 且文件还在**（`tier_of_path` 二次把关） |
| `purge_green_202` / `purge_green_ok` / `purge_files_gone` | `354-358` | 绿灯 purge 放行并真的删掉 |
| `purge_link_not_followed` / `purge_link_gone` | `359-361` | 递归永久删遇到 junction/符号链接**只摘链接、绝不进目标** |
| `purge_probe_link_ready` | `37-43` | 上面的前提：链接真的建起来了 |
| `recycle_not_classified` | `364-377` | 回收站里的路径不许出现在三灯位置里（`$recycle.bin` 排除） |
| `recycle_tree_skipped` | `600-631` | 伪造回收站里的 3MB 不许出现在扫描结果里，总大小不许被算进去 |
| `recycle_ok` | `396-403` | `/api/recycle` ≥1 项且字段齐全（`emit_recycle`） |
| `list_root` / `list_dup` | `380-393` | `/api/list` 根与子目录都能下钻，`parent` 字段正确 |
| `skip_dup_ok` | `415-420` | `skipDup=true` 后 `dup.groups==0` 且三灯不受影响 |
| `pick_folder_flow` | `533-596` | **真弹系统对话框**并走完"选中/取消"两条路（`pick_thread` + 轮询），Windows 专属 |
| `treemap_api` / `treemap_selftest` | `636-644` | `tools/test_treemap_api.py`：铺满/不重叠/误差/看得见/与 `/api/list` 同一套灯/**三条守卫**（404/400/403，`346-360`）；`--selftest` 验证判据自己会红 |

`tools/smoke_js.js` 里有一条间接盯本文件的：

| 判据 | 位置（`tools/smoke_js.js`） | 盯的是什么 |
|---|---|---|
| `embedded_scripts` | `109-114` | `web/index.html` 引的每个脚本都在 `tools/embed_assets.py` 的内嵌清单里（`pure.js` 在 `18` 行）——漏打包就是"页面要加载但 exe 里没有" |

---


---

## 10 · 纯函数层（`web/pure.js`）

**这个文件负责什么**：界面里所有"给定输入必定给出同一输出、且算错了不会报错只会让页面说假话"的逻辑，集中放在这一个文件里——格式化、速率与剩余时间、扫描结语、导出 Markdown/CSV、总览展示范围。**它不含任何 DOM 操作、不读全局状态、不发请求。**

**谁在用它**（grep 实测调用点）：

- `web/index.html:294`　`<script src="/pure.js"></script>`——浏览器里靠这个标签挂到 `window` 上，`app.js` 一行调用都不用改。
- `web/scan.js:128`　`const inst = speedSample(...)`——进度卡片算速率。
- `web/panels.js:16`　`const scope = overviewScope(rep, disks);`——总览决定展示单盘/多盘/目录。
- `web/panels.js:62`　`<p class="ov-conclusion" id="ov-conclusion">${ovConclusion(g, y, rr, rep.dup_waste || 0)}</p>`——总览结语。
- `web/panels.js:80-81`　`bind("exp-md", exportMd, ...)` / `bind("exp-csv", exportCsv, ...)`——两个导出按钮。
- `tools/smoke_js.js:117`　`const pure = require(path.join(ROOT, "web", "pure.js"));`——Node 里直接 `require`。

### 10.0 为什么把纯函数单独抽一层

文件头注释（`1-9`）讲得很清楚：

```js
1  /* cmchen Sonar · 前端纯函数层（浏览器 + Node 双模，零依赖）
2   *
3   * 借鉴 D:\项目\串口\js\pure.js 的做法：把"同样输入永远给同样输出"的东西单独放一层，
4   * 这样它们能被 Node 直接测，不用起浏览器。
5   *
6   * 这里的六个函数属于"算错了不会报错、只会让页面说假话"那一类（格式化、速率与剩余时间、
7   * 扫描结语、导出 Markdown/CSV），所以它们必须能被已知用例钉住。
8   * 浏览器里挂到 window（app.js 的调用一行都不用改），Node 里走 module.exports。
9   */
```

- **3-4** 这个做法是从作者自己另一个项目（`D:\项目\串口`）抄来的，不是本项目发明的。**"纯函数"**在这里的定义窄得很有用：没有 `document`、没有 `fetch`、没有可变全局。
- **6-7 那句话点出了这一层的存在价值**。一般的 bug 会报错，测试一跑就知道；而格式化函数和结语函数算错了，页面会**一本正经地显示一个假数字**——测试全绿、用户看到了"可省 1.5 TB"。这类错误只能靠**已知用例钉死**。
- **8** "浏览器里挂到 `window`，Node 里走 `module.exports`" 这一句在 `217-230` 有实现，是双模的技术底座。

```js
217    var api = {
218      human: human,
219      speedSample: speedSample,
220      etaText: etaText,
221      speedText: speedText,
222      ovConclusion: ovConclusion,
223      overviewScope: overviewScope,
224      scanStats: scanStats,
225      exportMd: exportMd,
226      exportCsv: exportCsv,
227    };
228    if (typeof module !== "undefined" && module.exports) module.exports = api;
229    for (var k in api) root[k] = api[k];
230  })(typeof window !== "undefined" ? window : globalThis);
```

- **230** 整个文件是个 IIFE（立即执行函数），参数 `root` 在**加载时**决定：浏览器里 `root = window`，Node 里 `root = globalThis`。**判断条件是 `typeof window !== "undefined"` 而不是 `typeof module !== "undefined"`**——顺序反了在某些打包环境里会出错。
- **228** Node 侧导出。用 `typeof module !== "undefined"` 包一层，是因为浏览器里根本没有 `module` 这个标识符，直接写会抛 ReferenceError。
- **229** 浏览器侧挂全局。**九个函数全部平铺挂上去，没有命名空间**——这就是 `app.js` 里 `human(...)` 能直接调用的原因（`scan.js:198`）。代价是污染全局，但这个页面只有一份代码，收益（`app.js` 零改动）更大。
- **217-227** `human: human` 这种同名同值的写法看起来啰嗦，但**保持显式是有意的**：如果写成 `human,` 一行，改名时不会有任何提示；而且这一层的导出清单是文档的一部分，写全了更好读。

**这套双模的直接收益，可以从判据上看出来**（`tools/smoke_js.js:116-164`）：**117** 一行 `require` 就拿到了全部九个函数，**不需要起浏览器、不需要 DOM、不需要任何 mock**；**118-123** 这类断言的形态是"喂三个具体数字，断言输出字符串**逐字相等**"——这是纯函数层最适合的判据形态：不需要容差、不需要"至少"、红了就是红了。

**边界的诚实说明**（`smoke_js.js:18-19`）："不做 DOM 解析、不画 canvas、不起浏览器。它只回答「能不能跑完、命名对不对、纯函数算得对不对」，不回答「画得好不好看」。"——**判据自己不干什么，也要写清楚**。

---

### 10.1 逐个函数

#### `human`：人类可读大小（`web/pure.js:13-19`）

```js
13    function human(n) {
14      if (!isFinite(n) || n <= 0) return "0 B";
15      const u = ["B", "KB", "MB", "GB", "TB"];
16      let i = 0;
17      while (n >= 1024 && i < u.length - 1) { n /= 1024; i++; }
18      return (i === 0 ? n : n.toFixed(n >= 100 ? 0 : 1)) + " " + u[i];
19    }
```

- **14** 三种退化输入归一：非有限（`NaN`、`Infinity`——JSON 里 `null` 转过来就是 `NaN`）、零、负数。**为什么返回 `"0 B"` 而不是空串**：调用点直接把它插进文案（`panels.js:57` 的 `约 ${human(g)}`），返回空串会出现"约 "这种破碎句子。**负数归到 0** 是因为字节数不可能为负，出现负数说明上游算错了，展示成 `0 B` 比展示 `-1 B` 安全。
- **17** `i < u.length - 1` 封顶在 TB。超出 1 PB 的数**不继续加单位**，就显示成 `1024 TB`——不会崩，也不会造出 `PB` 这个不在列表里的单位。
- **18 的 `n.toFixed(n >= 100 ? 0 : 1)` 是一处刻意的精度取舍**：≥100 时不写小数，<100 时保留一位。**这个阈值是"人眼分辨三位数整数和两位小数的界限"**，没有数学依据，是产品判断。`i === 0`（B）时不 `toFixed`，避免把数字变成字符串再靠隐式转换绕回来。
- 判据 `smoke_js.js:129-130` 的三个用例：`human(0)` 钉死退化分支；`human(1536)` 钉死"1536/1024=1.5 且 <100 所以留一位"；`human(1048576)` 钉死"1048576/1024/1024=1 且 ≥100 为假所以走 `toFixed(1)`"——**注意是 `"1.0 MB"` 不是 `"1 MB"`**。

#### `speedSample`：速率采样，退化就返回 -1（`web/pure.js:21-30`）

```js
21    /* 速度与剩余时间：两个纯函数（好单测、好反验）。
22     * 采样不足、字节倒退、总大小未知一律返回"没有"，绝不给用户编一个假数字。 */
23    function speedSample(prevBytes, prevMs, bytes, ms) {
24      if (prevBytes == null || prevMs == null) return -1;
25      const dt = (ms - prevMs) / 1000;
26      if (!(dt > 0.05)) return -1;
27      const db = bytes - prevBytes;
28      if (db < 0) return -1;
29      return db / dt;
30    }
```

- **22 那句注释是这一整层的价值观**：**"绝不给用户编一个假数字"**。这不只适用于这一层——`src/webserver.c` 的进度分母（`876-877`）、`/api/status` 的 `dup_offline`（`2416`）、`scanStats` 的"未记录"（`pure.js:80`）都是同一个原则的落地。
- **24** 用 `== null` 而不是 `=== null`：JS 的 `== null` 同时匹配 `null` 和 `undefined`（`scan.js:128` 传的就是 `progPrev ? progPrev.bytes : null`）。用 `=== null` 会漏掉 `undefined`。
- **26** `!(dt > 0.05)` 而不是 `dt <= 0.05`。**这是防 NaN 的写法**：如果 `ms` 是 `undefined`，`dt` 是 `NaN`，`NaN <= 0.05` 是 `false`（会放行！），而 `!(NaN > 0.05)` 是 `true`（正确拦住）。**所有和浮点比较有关的"应当拦住"的判断，都要写成 `!(x > y)` 而不是 `x <= y`**。
- **26 的 0.05 秒阈值**：间隔太短（比如连续两次 `/api/status` 在 5ms 内）的话，除出来的速率会被抖动放大到离谱的值。**50ms 是一个"抖动的量级远小于信号本身"的经验阈值**。**28** 字节倒退返回 -1：什么情况下会倒退？**去重阶段字节计数是冻结的**（`webserver.c:981` 那段锁外不写 `bytes`），而重扫会把 `bytes` 清零（`1026`）——两种情况下算出来的速率都没有意义。
- 判据 `smoke_js.js:124-128` 的三条用例分别钉住：正常路径（500 字节 ÷ 1 秒 = 500 B/s）、字节倒退、样本不足。**注释直接写在用例后面**说明每一条在防什么回归。

#### `etaText`：剩余时间（`web/pure.js:32-37`）

```js
32    function etaText(bytes, total, speedBps) {
33      if (!(total > 0) || bytes >= total || !(speedBps > 0)) return "";
34      const left = (total - bytes) / speedBps;
35      const t = left < 1 ? "不到 1 秒" : left < 60 ? Math.round(left) + " 秒" : Math.round(left / 60) + " 分钟";
36      return `约 ${speedLine(speedBps)} · 还剩 ${t}`;
37    }
```

- **33** 三个条件各自对应"算不出来"：`total <= 0`（不知道总量——自定义扫描第一次扫没有分母，`webserver.c:881-882` 就是这种情况）、`bytes >= total`（已经扫完了）、`speedBps <= 0`（没速度）。**全部返回空串**，`scan.js:131` 直接把空串写进 `prog-eta`，于是那一行是空的——**"不知道"在界面上表现为"不显示"，而不是显示一个假的"100%"**。**33 同样用了 `!(x > 0)` 的写法**，理由同 `speedSample:26`。
- **35** 三档文案：`不到 1 秒` / `N 秒` / `N 分钟`。用"不到 1 秒"而不是"0 秒"是因为 ETA 本身是个估计，说"0 秒"会被当成"已经完成了"。**36** 复用了 `speedLine`（见下）。
- 判据 `smoke_js.js:118-123` 的四条用例钉死：`(500,1000,100)` → `"约 100 B/s · 还剩 5 秒"`；`(0,1000,0)` → `""`；`(1000,1000,100)` → `""`（已完成）；`(0,10485760,2097152)` → `"约 2.0 MB/s · 还剩 5 秒"`。**注意中间那个 `·` 是 U+00B7 不是 U+2022**——用例里打错，全盘皆红。

#### `speedLine` / `speedText`：两条路共用的速度口径（`web/pure.js:39-52`）

```js
39    /* 速度段的格式化（etaText 与 speedText 共用一个口径，两条路的"约 X MB/s"长得一样） */
40    function speedLine(speedBps) {
41      if (!(speedBps > 0)) return "";
42      return speedBps >= 1048576 ? (speedBps / 1048576).toFixed(1) + " MB/s"
43        : speedBps >= 1024 ? Math.round(speedBps / 1024) + " KB/s"
44          : Math.max(1, Math.round(speedBps)) + " B/s";
45    }
```

```js
47    /* 只有速度、没有总大小时的口径：首次扫一个没扫过的目录给不出分母，
48     * 进度退化为不定式，ETA 行如实只报速度——宁可少说，不编一个假剩余时间。 */
49    function speedText(speedBps) {
50      const sp = speedLine(speedBps);
51      return sp ? "约 " + sp : "";
52    }
```

- **39 那句注释说明为什么要拆出 `speedLine`**：全盘扫描有分母（走 `etaText`），自定义目录第一次扫没分母（走 `speedText`）。如果两条路各写一份格式化，用户会看到"约 2.0 MB/s"和"约 2 MB/s"两种写法，**同一个速度在界面上长得不一样**。共用一个口径就消除了这个不一致。
- **44 的 `Math.max(1, ...)`**：小于 0.5 B/s 时 `Math.round` 会返回 0，显示成 `0 B/s` 比不显示更糟（用户会以为卡住了）。**下限抬到 1** 是一个"宁可夸大一点点也不显示零"的取舍。
- **47-48** 又是"宁可少说"：没有总量就不给 ETA，只报速度。**51** `speedBps <= 0` 时 `sp` 是空串，`: "约 "` 加个前缀就变成"约 "了，所以要判一次。

#### `ovConclusion`：扫描结语（`web/pure.js:54-68`）

```js
54    /* 扫描结语：一个数字 + 一句提醒，纯函数（好单测）。数字全部来自接口。
55     * 不把绿灯和重复文件相加——两者可能重叠，相加会虚报，宁可分开说。 */
56    function ovConclusion(g, y, rr, dupWaste) {
57      if (!(g > 0) && !(dupWaste > 0)) {
58        return rr + y > 0
59          ? `这次没发现能直接清的：🟡 ${human(y)} 要你自己看一眼、🔴 ${human(rr)} 别手动删。`
60          : "这次没发现可清理的内容——盘很干净。";
61      }
62      let s = "本次可清：";
63      if (g > 0) s += `🟢 绿灯 <b>${human(g)}</b>`;
64      if (dupWaste > 0) s += `${g > 0 ? " ＋ " : ""}重复文件最多 <b>${human(dupWaste)}</b>`;
65      if (g > 0 && dupWaste > 0) s += "（可能重叠，别相加）";
66      s += "；清完记得<b>清空回收站</b>才真正释放空间。";
67      return s;
68    }
```

- **55 那句注释解释了一个具体的数字陷阱**。绿灯（缓存/临时文件）和重复文件**会重叠**：一份 800MB 的 npm 缓存，既是绿灯、里面也可能有重复文件。把两个数相加得到"可清 1.6 GB"是**虚报**——真删的时候会发现只能省 800MB。**宁可分开说、并明说"可能重叠，别相加"**，比给一个漂亮但错的总数好。
- **56** 用 `!(g > 0) && !(dupWaste > 0)` 而不是 `g <= 0 && dupWaste <= 0`，理由和 `speedSample:26` 一样（防 NaN 放行）。
- **57-61** 两句话的分支：没有任何可清项时，如果有黄灯/红灯，就提示"这两个别乱动"（用户扫完发现"可清 0 B"会以为程序坏了）；如果连黄红都没有，就说"盘很干净"。
- **63-64** 绿灯和重复文件分别加，**`64` 里的 `${g > 0 ? " ＋ " : ""}`** 负责分隔符——只在两个都存在时才加。**65** 关键的一句提醒。**它每次都出现**（不管有没有绿灯），因为这是整个程序的用户教育核心：**移到回收站不等于释放空间，清空回收站才释放**。报告里也带同样的话（`webserver.c:1941` 的 `recycle_seen`、纯函数 `exportMd:140`）。
- **63-66 里的 `<b>` 标签**：`panels.js:62` 把返回值直接插进 `innerHTML`（所以标签能生效），而 `exportMd:113` 会 `.replace(/<\/?b>/g, "")` 剥掉（Markdown 里不该有 HTML 标签）。**同一个函数服务两个渲染目标，这是它必须保持纯函数的原因之一**。
- 判据 `smoke_js.js:131-135`：**132** 喂 100 + 50，**133** 断言**输出里不出现 "150"** 且**必须出现"重叠"**——一条非常具体的负向断言，盯的就是 `55` 那行注释说的虚报问题。**134-135** 四零输入必须出现"干净"。

#### `scanStats`：体检数据段（`web/pure.js:70-86`）

```js
70    /* 扫描体检数据段（导出用）：用时、整体速度、文件/文件夹规模。
71     * 数字全部来自内核 JSON（rep.scan.ms/total_ms + rep.stats）；缺字段就如实说"未记录"。
72     * total_ms 含找重复文件的时间（勾了"同时找重复文件"才有），速度按总时长算，不掺水分。 */
73    function scanStats(rep) {
74      const sc = rep.scan || {};
75      const st = rep.stats || {};
76      /* 计时器精度约 15ms：小目录可能取到 0，如实写"不到 1 秒"而不是"0 毫秒" */
77      const fmtMs = (ms) => (ms >= 1000 ? (ms / 1000).toFixed(1) + " 秒" : (ms > 0 ? ms + " 毫秒" : "不到 1 秒"));
78      const speed = (sc.total_ms > 0 && st.total_size > 0) ? st.total_size / (sc.total_ms / 1000) : 0;
79      return {
80        used: sc.total_ms != null ? fmtMs(sc.total_ms) : "未记录",
81        scanUsed: sc.ms != null ? fmtMs(sc.ms) : "未记录",
82        speedText: speed > 0 ? speedLine(speed) : "未记录",
83        files: st.files != null ? st.files.toLocaleString() : "未记录",
84        dirs: st.dirs != null ? st.dirs.toLocaleString() : "未记录",
85      };
86    }
```

- **71-72** 数字**全部来自内核**（`webserver.c:1808-1813` 的 `"scan":{"ms":%u,"total_ms":%u}`）。前端只做排版，**一个数字都不自己编**。这是整个项目"数字口径统一在内核"的分工。**72** `total_ms` 含去重时间，所以整体速度按总时长算——**不掺水分**（如果只用扫描段的时间除，得到的"整体速度"会比实际快得多）。
- **76-77 的注释是一个计时器事实**：`GetTickCount` 的精度约 15ms，扫一个小目录可能 `total_ms` 取到 0。显示"0 毫秒"像是坏了，**显示"不到 1 秒"是把精度限制如实说出来**。三档：`>= 1000` 用秒（一位小数）、`> 0` 用毫秒（整数）、否则"不到 1 秒"。
- **78** 速度要两个条件同时满足。任一为 0 → 速度为 0 → `82` 输出"未记录"。**除以 0 会得 Infinity**，所以这个双条件是必需的。**80-84** 每行都是 `!= null ? 格式化 : "未记录"` 的同构结构。**字段缺失时显示"未记录"而不是 `0` 或 `NaN`**——一个假的 0 会被当成"扫了 0 个文件"。
- **83-84** 用 `toLocaleString()` 加千位分隔符。这会让输出**依赖运行环境的 locale**（不同机器可能给不同分隔符），是一个可讨论的取舍：界面可读性换来了"导出文件在不同机器上不完全一致"。
- **这一段是 v2.2.0 才加的**（`docs/课程设计报告.md:1059`），动机是"这次扫了多少、多快"是内核算的，前端只排版。

#### `exportMd`：导出 Markdown（`web/pure.js:88-143`）

这个函数 56 行，是全文件最长的一个。它把报告 JSON 排版成一份能粘进文档的 Markdown。

```js
88    /* ---------- 导出扫描结果（Markdown / CSV）----------
89     * 数字全部来自 C 内核算出的报告 JSON（这里只做排版，不编任何数字）。
90     * 为什么要它：写报告、交给别人看、留档——截图不如一份能粘进文档的表。 */
91    function exportMd(rep) {
92      const g = rep.tiers.green, y = rep.tiers.yellow, r = rep.tiers.red;
93      const L = [];
94      L.push("# cmchen Sonar 扫描报告", "");
95      L.push(`- 生成时间：${new Date().toLocaleString()}`);
96      L.push(`- 扫描范围：${rep.roots.join("、")}（模式：${{ full: "全盘", quick: "快速", custom: "自定义" }[rep.mode] || rep.mode}）`);
97      L.push(`- 规模：${rep.stats.files.toLocaleString()} 个文件 · ${rep.stats.dirs.toLocaleString()} 个文件夹 · 共 ${human(rep.stats.total_size)}`);
```

- **90** "截图不如一份能粘进文档的表"——这是功能存在的理由，也解释了为什么输出格式是 Markdown 而不是 HTML。
- **93-94** 用一个 `L` 数组收集行，最后 `join("\n")`（`142`）。**不用字符串 `+=`**：JS 的字符串不可变，每次 `+=` 都是一次全量拷贝，几百行拼下来是平方级开销。**94** 一次 push 两个元素（标题和空行）——空行在 Markdown 里是段落分隔符，不能省。
- **96** 模式名走一张内联的对象字面量做映射（`full` → "全盘" 等），`| rep.mode` 兜底未知模式。**这个映射在前端做是因为它是纯展示**，内核那边给的是原始的 `mode` 字符串（`webserver.c:1769`）。**97** 千位分隔符 + `human()` 格式化，和界面口径一致。

三盏灯表格与重复文件段：

```js
112      L.push("", "## 结论", "");
113      L.push(ovConclusion(g.total, y.total, r.total, rep.dup_waste || 0).replace(/<\/?b>/g, ""));
114      L.push("", "## 三盏灯（能不能删）", "");
115      L.push("| 灯 | 类别 | 大小 | 位置数 | 能不能删 | 怎么删 |");
116      L.push("|---|---|---|---|---|---|");
117      const rowOf = (icon, it, can, how) => `| ${icon} | ${it.label} | ${human(it.size)} | ${it.places} | ${can} | ${how} |`;
118      g.items.forEach((it) => L.push(rowOf("🟢", it, it.can_delete, it.how)));
119      y.items.forEach((it) => L.push(rowOf("🟡", it, it.can_delete, it.how)));
120      r.items.forEach((it) => L.push(rowOf("🔴", it, it.can_delete, it.how)));
121      L.push("", `合计：🟢 ${human(g.total)} · 🟡 ${human(y.total)} · 🔴 ${human(r.total)}`);
```

（`112-121` 全部在 `exportMd` 的函数体内，所以是 4 空格缩进——这一段最容易在誊抄时少抄一级，看起来"像对了"其实行号和内容对不上。）

- **113** 复用 `ovConclusion`（所以它必须是纯函数、不能碰 DOM），然后**剥掉 `<b>` 标签**。这是同一个纯函数服务两个渲染目标的具体证据。
- **115-116** 表头和分隔行。**Markdown 表格要求第二行是 `|---|---|`**，少一行就渲染成普通段落。
- **117** `rowOf` 是局部箭头函数，参数顺序 `(icon, it, can, how)` 有点怪（`can` 传的是 `it.can_delete`、`how` 传的是 `it.how`），因为**列的顺序是"能不能删"在"怎么删"之前**。写成参数是为了三盏灯三行完全复用同一套格式。
- **118-120** 三行结构完全一样，只有图标不同。`accept_web.sh` 的 `report_ok`（`221-235`）保证这三个 `items` 数组都非空、`can_delete`/`how`/`what`/`consequence` 四段人话都非空——**所以这三行不会输出空单元格**。

```js
122      L.push("", "## 重复文件", "");
123      if (rep.dup.groups > 0) {
124        L.push(`共 ${rep.dup.groups} 组，处理掉最多可省约 ${human(rep.dup_waste)}。`, "");
125        L.push("| 组 | 份数 | 单份大小 | 可省 | 建议保留 |");
126        L.push("|---|---|---|---|---|");
127        (rep.dup.items || []).forEach((grp) => {
128          const mem = (m) => (typeof m === "string" ? m : m && m.path) || "";
129          L.push(`| ${mem(grp.members[0]).split("/").pop()} | ${grp.members.length} | ${human(grp.size)} | ${human(grp.size * (grp.members.length - 1))} | ${mem(grp.members[0])} |`);
130        });
131      } else {
132        L.push("这次扫描没发现重复文件。");
133      }
```

- **123-133** 有重复才出表，否则出一句"这次扫描没发现重复文件"（`132`）。**导出的表只覆盖前 `DUP_MAX_ITEMS=50` 组**（`webserver.c:1900`），但 `124` 行的"可省约"是**全量总数**（`webserver.c:1898-1899`）——**表是抽样、数字是全量**，这一点在导出文件里没有说明，是个诚实性上可以更好的地方。
- **128 `mem` 这个小函数处理了两种形状**：`typeof m === "string"` 还是对象。内核发的是对象 `{"path":"..."}`（`webserver.c:1919`），但旧版本/CLI 导出发的是裸字符串——**兼容两种形状是为了让导出不因为内核版本变化而崩**。`|| ""` 兜住 `null`。
- **129 第一个单元格用 `split("/").pop()`**（只取文件名）而最后一列用完整路径。**同一行的两个单元格展示的是同一个路径的两种视图**。**129 的"可省" = `size × (份数 - 1)`**：保留一份、删掉其余，和 `webserver.c:1898` 的算法一致。

收尾（`134-143`）：

```js
134      L.push("", "## 占地方最大的 20 个目录", "");
135      L.push("| # | 大小 | 路径 |");
136      L.push("|---|---|---|");
137      (rep.top_dirs || []).forEach((it, i) => L.push(`| ${i + 1} | ${human(it.size)} | ${it.path} |`));
138      L.push("", "## 说明", "");
139      L.push("- 所有数字来自扫描那一刻的快照；删掉东西后请重新扫描刷新。");
140      L.push("- 删除只进回收站；**清空回收站才真正释放空间**。");
141      L.push("- 本报告由 cmchen Sonar 生成（纯 C 内核 + 本机界面，无联网）。");
142      return L.join("\n") + "\n";
143    }
```

- **134** "20 个"是硬编码的文案，而实际条数是 `rep.top_dirs.length`（内核给 `TOPK=20` 个，`webserver.c:39`）。**两者一致是靠约定，不是靠代码保证**——如果内核改了 `TOPK`，标题就会说谎。**137** `|| []` 兜住字段缺失。**139** 提醒用户数字是快照，删完要重扫——因为程序**不缓存扫描结果**（`webserver.c:2467-2475` 每次 `/api/report` 都是同一份缓存，直到下次扫描覆盖）。
- **140** "清空回收站才真正释放空间"这句和 `ovConclusion:66` 是同一句话的三个副本之一。**142** 行尾补 `\n`（POSIX 文本文件的惯例）。**注意这里用 `\n`，而 `exportCsv:178` 用 `\r\n`**——两种格式的行尾约定不同，各按各的来。

#### `exportCsv`：导出 CSV + 防公式注入（`web/pure.js:145-179`）

```js
145    function exportCsv(rep) {
146      const esc2 = (v) => {
147        let s = String(v == null ? "" : v);
148        /* 表格公式注入防线：= + - @ 开头的单元格先加一个前导单引号（Excel 里显示不变、
149         * 但不会再被当公式求值）；文件名/路径都是被扫描目录里的不可信输入。 */
150        if (/^[=+\-@]/.test(s)) s = "'" + s;
151        return `"${s.replace(/"/g, '""')}"`;
152      };
```

- **148-149 那段注释点明了威胁模型：文件名是"被扫描目录里的不可信输入"**。用户在自己的 `D:\Downloads` 里放一个叫 `=1+1|cmd|... .txt` 的文件（老式 CSV 注入攻击），导出的 CSV 在 Excel 里一打开就被当公式执行。**这不是假想——把用户目录内容原样写进一个会被 Excel 打开的文件，这条数据链是通的。**
- **150** 四种前缀 `= + - @` 是 Excel/LibreOffice 会当公式求值的全部触发字符。加一个**前导单引号**（`'`）是 Excel 的"当文本处理"惯例：**界面显示不变，但不再求值**。这比过滤字符温和得多——过滤会破坏合法文件名。
- **151** `"` 转成 `""` 是 CSV 的标准转义（RFC 4180）。整个单元格无条件加引号，省掉"什么时候需要加"的判断。**147** `v == null` 兜住 `null`/`undefined`；`String()` 保证后面 `.replace` 有方法可调。**所有单元格都过这一道**，`154`/`158-160`/`164`/`166`/`169`/`172`/`176` 里每一行末尾的 `.map(esc2).join(",")` 就是这个防线。

三段输出（`153-176`）的结构：

```js
153      const L = ["区段,项目,大小(字节),大小,位置数,备注"];
154      L.push(["总览", "扫描合计", rep.stats.total_size, human(rep.stats.total_size), "", rep.roots.join(" ")].map(esc2).join(","));
155      {
156        const stx = scanStats(rep);
157        const sp = (stx.speedText === "未记录") ? "" : stx.speedText;
158        L.push(["体检数据", "扫描用时（目录树）", "", stx.scanUsed, "", ""].map(esc2).join(","));
159        L.push(["体检数据", "总用时（含找重复）", "", stx.used, "", ""].map(esc2).join(","));
160        L.push(["体检数据", "整体速度", "", sp, "", "按总时长折算"].map(esc2).join(","));
161      }
```

- **153** 表头**故意不加引号也不走 `esc2`**——它是自己写的常量，不含不可信数据。这是对的：不该对自己的常量也跑一遍转义。
- **157** `"未记录"` 转成空单元格。**CSV 里写"未记录"不如留空**——留空表示"数据不可用"，写字面量会被下游脚本当成一个真的值。
- **155 那个孤立的 `{ }`** 是给 `156-160` 三行体检数据划个作用域块（`const stx` 只在块内可见）。纯粹是可读性考虑。

```js
162      const tiers = [["🟢 可自动清理", rep.tiers.green], ["🟡 需人工判断", rep.tiers.yellow], ["🔴 谨慎清理", rep.tiers.red]];
163      tiers.forEach(([nm, t]) => {
164        L.push(["三盏灯", nm, t.total, human(t.total), (t.items || []).length, ""].map(esc2).join(","));
165        (t.items || []).forEach((it) => {
166          L.push(["三盏灯·明细", it.label, it.size, human(it.size), it.places, it.how].map(esc2).join(","));
167        });
168      });
```

- **163** 数组解构 `([nm, t])` 是 ES6 的简写，等价于 `function(nm_t)` + `nm_t[0]`/`nm_t[1]`。
- **164-167** 先出一行"这一档的合计"，再出若干行"这一档的明细"。**`it.how`（怎么删）是最后一段人话**，`accept_web.sh:231-232` 保证它非空。

```js
178      return "\ufeff" + L.join("\r\n") + "\r\n";   /* 带 BOM：Excel 打开中文不乱码 */
```

- **178 那个 `\ufeff` 是 BOM（字节顺序标记）**。**没有它，Excel 打开 UTF-8 的 CSV 会按本地代码页猜编码，中文路径全变乱码**。这是"用户拿到的是能双击打开的文件"和"文件里的字节是对的"之间的取舍——BOM 让 Excel 认对编码，但也让某些 CSV 解析库把第一个字段名读成 `\ufeff区段`。注释直接写了原因。
- 判据 `smoke_js.js:154-164`：**159** 构造一个路径叫 `=1+1` 的目录专门喂给导出，**162** 断言输出里**必须出现 `"'=1+1"`**（带引号、带前导单引号）——一条精确到字符的正向断言。**155-160 那个最小报告对象**值得注意：它只有 `exportCsv` 用到的字段，没有 `top_files`。**这说明 `exportCsv` 对缺失字段用了 `|| []` 兜底**，所以判据能只喂最小输入。这是"纯函数 + 防御式取值"带来的可测性。

#### `overviewScope`：总览该展示什么（`web/pure.js:181-215`）

这是 v2.3.0 新加的（`docs/课程设计报告.md:1118`），解决"全盘扫描时总览只跟着第一块盘走"的反馈。

```js
181    /* 总览该展示什么：随扫描模式走（纯函数：喂报告头 + 系统盘表，返回分派结果）
182     * - full  ：扫的是本地固定盘（plan 的口径）→ 返回"扫到的盘"一览 + 合计；
183     * - quick ：扫的是一块盘（C 盘减系统目录）→ 返回这块盘；
184     * - custom：扫的是一个目录 → 只看"这个目录占了多少"，不拿任何盘来比。
185     * 数字只做摘取与求和；拿不到盘表时退回一块空盘（调用方如实显示 0），不编数。 */
186    function overviewScope(rep, disks) {
187      const list = (disks || []).filter((d) => d && d.total > 0);
188      const driveOf = (root) => {
189        const m = String(root || "").match(/^([A-Za-z]):/);
190        return m ? m[1].toUpperCase() + ":" : "";
191      };
192      const st = (rep && rep.stats) || {};
193      if (!rep || rep.mode === "custom") {
194        return { kind: "dir", dirBytes: st.total_size || 0, files: st.files || 0, dirs: st.dirs || 0 };
195      }
```

- **181 "（纯函数：喂报告头 + 系统盘表，返回分派结果）"** 这半句就是它的接口契约：吃 `rep`（报告头）和 `disks`（`/api/disks` 的结果），吐一个**分派结果**。`kind` 字段决定 `panels.js` 走哪条渲染分支（`16` 之后 `32`/`40`/`48` 三种 lead 文案）。
- **184** 自定义模式"不拿任何盘来比"——这是修 bug 的核心。旧版拿所在整盘的数字当主角，扫一个 2GB 的项目目录却显示"D 盘用了 300GB"，毫无意义。
- **187** 过滤掉 `total <= 0` 的盘（空盘、光驱无介质）。**同时兜住 `null` 元素**。
- **188-191 `driveOf` 从根路径提取盘符**。正则 `^([A-Za-z]):` 匹配 `C:\` → `C:`。POSIX 模式下根是 `/`，匹配不上返回 `""`，于是 `199-200` 的 `if (!L) return;` 会跳过——**POSIX 上这个函数退化成"拿不到盘表时退回空盘"那条路**。这不是 bug，是"扫描模式 × 平台"的自然结果，但代码里没有注释说明。
- **193-194** 自定义模式（或者 `rep` 都没有）直接返回目录口径，**根本不碰 `disks`**。

```js
196      const isFull = rep.mode === "full";
197      const picked = [];
198      ((rep.roots) || []).forEach((root) => {
199        const L = driveOf(root);
200        if (!L) return;
201        const d = list.find((x) => String(x.letter || "").toUpperCase().startsWith(L) &&
202                                  (!isFull || x.type === "fixed"));
203        if (d && picked.indexOf(d) < 0) picked.push(d);
204      });
205      if (!picked.length) {
206        const empty = { letter: "", total: 0, used: 0, free: 0 };
207        return isFull ? { kind: "disks", disks: [empty], sum: empty }
208                      : { kind: "disk", disk: empty };
209      }
210      if (!isFull) return { kind: "disk", disk: picked[0] };
211      const sum = picked.reduce((a, d) => ({
212        total: a.total + (d.total || 0), used: a.used + (d.used || 0), free: a.free + (d.free || 0),
213      }), { total: 0, used: 0, free: 0 });
214      return { kind: "disks", disks: picked, sum: sum };
215    }
```

- **201-202** 两个条件：盘符前缀匹配，**且（全盘模式下必须是 `fixed` 固定盘）**。第二个条件对应 `webserver.c:255-256` 里 `xvolumes` 返回的类型——可移动盘、光驱、网络盘不该被当成"全盘扫描的一部分"。
- **203** `picked.indexOf(d) < 0` 去重。**扫描根表可能出现指向同一块盘的重复项**（比如 plan 把 `C:\` 和 `C:\Users` 都列进 roots），不去重的话合计会翻倍。
- **205-209 拿不到盘表时退回一块空盘**，注释 `185` 说"调用方如实显示 0，不编数"。**返回 `[empty]` 而不是 `[]`** 是刻意的：调用方（`panels.js:22`）会 `.map` 遍历 `scope.disks`，返回空数组会让渲染分支整个跳过、页面出现空白；返回一块全 0 的盘则显示"0 B / 0 B"——**结构一致、数字诚实**。
- **210** 快速模式只取第一块盘（快速模式本来就只扫一块）。**211-213** 全盘合计，三个数分别加、`|| 0` 兜住缺失。**合计是逐盘加出来的，不是"再问一次系统"**——保证页面上的合计和上面的逐行数字自洽。**214** 返回 `kind: "disks"` 和 `kind: "disk"`（**有复数没复数**）是给调用方的分派信号。
- 判据 `smoke_js.js:137-152`：**142** 特意放了一块 `removable` 的 E 盘，而 **144 的 full 用例只扫 C/D 两块**——`length === 2` 顺带验证了"全盘模式只认 `fixed`"这条过滤（如果 `202` 那个 `x.type === "fixed"` 条件写漏了，这里会变成 3）。**148** `sum.total === 1500`（1000+500）、`sum.used === 800`（700+100），把三个字段的合计全验了。**149** 快速模式 `disk.letter === "C:\\"`（JS 字符串里反斜杠要转义）。**150** 自定义模式 `dirBytes === 123 && files === 4`；**146** 传的根是 `"D:\\项目"`（一个目录不是盘），正好验证了自定义模式根本不碰盘表这条路径。**147-152 的失败消息**把 `kind`、`disks.length`、`sum` 全打出来，方便定位是哪个分支错了。

---

### 10.2 边界与坑

**这个文件不做什么**：

- **不碰 DOM、不发请求、不读时钟以外的环境**。唯一的例外是 `exportMd:95` 的 `new Date()`——那让 `exportMd` **不是严格意义的纯函数**（同样的报告两次导出的"生成时间"不同）。这是有意的：报告就该带生成时间，而且判据没有对 `exportMd` 做逐字相等断言。
- **不做 HTML 转义**。`exportMd`/`exportCsv` 里的路径直接插进模板串，`ovConclusion` 返回的字符串带 `<b>` 标签。这在"导出成文件"的口径下是对的（用户自己看），但如果有人把这些返回值直接塞进 `innerHTML` 而不先过 `esc()`（`app.js:48-50` 就有 `esc`），就是一个 XSS 口子。**当前 `panels.js:62` 的 `ovConclusion` 结果确实是直接插进 innerHTML 的**——里面的内容全是 `human()` 格式化过的数字和固定文案，没有用户可控的字符串，所以安全；但这是个**依赖"参数只传数字"的隐式约定**，代码里没有注释标记。
- **不校验入参**。`human("abc")` 会返回 `0 B`（`isFinite("abc")` 为 false），不报错。`exportMd(null)` 会抛 TypeError。这是"调用方保证入参形状"的风格。

**会退化的输入**：

- **`exportMd` 假定 `rep.tiers.green/yellow/red` 都存在**（`92` 直接解构）。少一个就抛。
- **`exportCsv` 用 `|| []` 兜住所有可选数组**（`165`/`170`/`175`），所以它能用**最小报告对象**跑（判据 `155-160` 就是这么做的）。`exportMd` 没有这种兜底——**两个导出函数的防御程度不一样**，`exportMd` 更依赖调用方。
- **`scanStats` 的 `toLocaleString()` 依赖环境 locale**，不同机器可能给不同的分隔符。
- **`overviewScope` 在 POSIX 上退化**（`189` 的正则只匹配盘符），全部落进 `205-209` 的空盘分支。

**关于"两幕进度的 dup 纯函数"——这一层没有**：全文件 grep `dup` 只有 10 处命中（`56`/`57`/`64`/`65` 是 `ovConclusion` 的参数、`113`/`123`/`124`/`127` 是 `exportMd` 的重复文件段、`169`/`170` 是 `exportCsv` 的重复文件段），**没有 `dup_c1`/`dup_c2` 相关的纯函数**。去重两幕的进度目前是在 `scan.js:82-112` 里**内联**算的（读 `/api/status` 的 `dup_stage`/`dup_c1`/`dup_c2_done`/`dup_c2`），并没有抽进这一层。`docs/课程设计报告.md:1128` 说"去重两幕进度纯函数用例（并入 `js_smoke`）"——实际 `smoke_js.js` 里盯这件事的是 `dedup_display`（`78-89`），它是对 `app.js` **源码的文本检查**（正则匹配 `st.dup_c1_done`、不许出现 `=== "dedup" ? 100`），不是纯函数用例。**这一条我按代码实况写，请以代码为准。**

---

### 10.3 哪些判据盯着它

| 判据/脚本 | 位置（`tools/smoke_js.js`） | 盯的是什么 |
|---|---|---|
| `syntax_pure.js` | `39-43` | 文件能被 `vm.Script` 解析——语法错误在浏览器里就是白屏 |
| `scripts_exist` | `105-107` | `index.html` 引的 `/pure.js` 在 `web/` 下真实存在 |
| `embedded_scripts` | `109-114` | `pure.js` 在 `tools/embed_assets.py:18` 的内嵌清单里——漏打包就是"页面要加载但 exe 里没有" |
| `human_units` | `129-130` | `0 B` / `1.5 KB` / `1.0 MB` 三个用例，含退化分支 |
| `speed_known_cases` | `124-128` | 正常速率、字节倒退、样本不足（后两条必须返回 `-1`） |
| `eta_known_cases` | `118-123` | 四条：正常、速度为 0、已完成、无分母（后三条必须返回 `""`） |
| `conclusion_no_sum` | `131-133` | 输出里不许出现相加的 "150"，且必须含"重叠" |
| `conclusion_clean` | `134-135` | 四零输入必须出现"干净" |
| `overview_scope` | `137-152` | 全盘=2 块 fixed 盘+合计 1500/800、快速=单盘、自定义=只看目录 |
| `csv_formula_guard` | `154-164` | 路径 `=1+1` 导出后必须变成 `"'=1+1"` |
| `iso_pure_roundtrip` | `accept_web.sh:502-503` | exe 里解出来的 `pure.js` 必须与 `web/pure.js` 字节相同（`serve_static` 内嵌分支） |

没有判据直接盯的：`scanStats`、`exportMd`、`speedLine`、`speedText`。前两者走的是间接覆盖——`exportMd` 的字段完整性由 `accept_web.sh:221-235` 的 `report_ok`（保证内核给的 JSON 有这些字段）间接保证，`scanStats` 由 `docs/课程设计报告.md:1059` 描述的"导出的 Markdown 必须含'体检数据'"那条验收盯着（在别的脚本里）。**这是一处覆盖缺口，值得记一笔。**


---
