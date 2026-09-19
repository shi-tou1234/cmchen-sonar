# DiskSight · 磁盘空间管家（数据结构课程设计）

**这是一个给小白看的磁盘空间工具：双击 `build\dsight.exe`，浏览器自动打开一个本机页面——扫一扫，就能看懂硬盘被什么吃掉了、哪些能放心删、哪些千万别动。**

- **计算内核全部是手写 C（C99 / MinGW-w64）**：目录扫描树、矩形树图、Top-K、重复文件去重、三级清理建议、快照对比，一个进程跑完，无子进程。
- **界面是本机网页**：C 程序里用 winsock 手写了一个最小 HTTP 服务，只绑 127.0.0.1；页面是原生 HTML/CSS/JS（米黄纸卡风格、明暗双模式），**无 node、无构建工具、无外部 CDN**。
- **删除永远只进回收站**（可还原），没有"直接删除"按钮。

## 三种扫描怎么用

| 模式 | 扫哪里 | 什么时候用 |
|---|---|---|
| **全盘扫描** | 所有固定硬盘都看一遍（光驱/网络盘/U盘自动跳过） | 想做一次彻底大扫除，不着急 |
| **快速扫描** | C 盘常用位置，整棵跳过 `C:\Windows\` 系统目录 | 日常清理，最快 |
| **自定义扫描** | 你自己填一个文件夹（例如 `D:\下载`） | 只想细看某个地方 |

扫描过程只读不删；扫描中显示实时进度（文件数/累计大小/当前目录）。结果页从上到下：**磁盘总览（分段容量条+空间地图）→ 占用排行 Top20 → 执行建议 → 🟢🟡🔴 三盏灯清理建议 → 长期好习惯**。

每条清理建议都是小白四段话：**这是什么 / 能不能删 / 删了会怎样 / 怎么删**。

🟢 **可自动清理**（缓存临时文件，删了会自己长回来）→ 直接给「移到回收站」按钮；
🟡 **需人工判断**（可能是你要的东西）→ 给「打开位置」按钮，亲眼看一眼再决定；
🔴 **谨慎清理**（软件本体和数据）→ 不给删除按钮，只讲正规卸载途径。

## 怎么构建运行

```bat
build.bat cli          :: 产物 build\dsight_cli.exe，并复制一份 build\dsight.exe（双击即用，自动开浏览器）
build.bat clean        :: 清 build 中间产物
bash tools/run_tests.sh:: 一条命令全量验收（末行 ALL PASS assertions=64 skipped=0）
bash tools/accept_web.sh :: 网页端单独验收（起服务→API/页面/trash 探针 14 断言）
```

CLI 旗标（自动化/答辩演示用）：
`--dump-json|--dup-json <root> <out>`、`--tiers-json <root> <out>`、`--plan full|quick|custom [--root PATH]`（打印生效扫描计划）、`--snap-save/--snap-info/--snap-diff`、`--trash <path>`、`--serve [--port N] [--root PATH]`（不给端口自动挑空闲并打印 `SERVE http://127.0.0.1:<port>`）。

## 自建数据结构与算法（每个都是"是什么/为什么选它"）

| 结构/算法 | 是什么 | 为什么选它 |
|---|---|---|
| 目录树（arena+链式索引） | 节点存进动态数组，父子兄弟用 int 索引串联（src/scan.c） | 递归指针树在几十万文件下栈会爆；索引森林可序列化（快照直接落盘）、缓存友好 |
| 显式句柄栈扫描器 | FindFirstFileExW 逐目录压栈/弹栈，分批推进（后台线程 40ms 批） | 单线程扫描逻辑无线程同步坑；junction/符号链接硬闸防无限递归（reparse 过滤，反向验证过） |
| 扫描计划 + 排除前缀匹配 | `--plan full/quick/custom` 生成"扫哪里/跳哪里"，排除按"全路径=前缀或前缀+\，大小写不敏感"匹配（src/plan.c） | 快速扫描跳过 C:\Windows 就是这张表；计划本身可 `--plan` 打印做机器断言 |
| squarified treemap | Bruls 经典分行，先归一像素面积再整数铺满（src/treemap.c 纯函数） | 长宽比<2 的可验证性质让"面积=大小"诚实可读；纯函数可手算单测（逐像素覆盖法验证铺满不重叠） |
| 定长 K 小顶堆 Top-K | 容量 K 的小顶堆全遍历取最大 K 个（src/topk.c） | 百万文件取前 20 是 O(n log K)，排序是 O(n log n)；不占额外内存 |
| 三级哈希分桶去重 | 大小分桶→头尾 4KB 抽样 xxh64→全量 xxh64，硬链接(卷号+索引)去重（src/dedup.c） | 99% 文件在第一级就被免费排除；抽样先筛避免大文件全量读，业内 jdupes/rmlint 同款流水线 |
| 开放寻址+链式哈希表（手写） | 槽链+精确键分组（dedup.c 内部） | 键=尺寸/哈希值天然 uint64；踩过的真坑：把槽链当同组会出假阳性，已按精确键分组并有陷阱对测试把关 |
| 跨盘去重精确合并 | 每根扫完各自去重，组带全量 xxh64，按 (大小,哈希) 合并（src/webserver.c） | 只按大小并组会假阳性；哈希配对让"全盘模式"的重复文件清单依然可信 |
| 规则表三级分类 + 四段人话 | 路径模式→绿/黄/红 + 每规则 label/what/can_delete/consequence/how（src/rules.c） | 只有"存在删除决策"的对象进灯；文案与判级同表维护，改一处两边一致 |
| 快照二进制 DSNK + CRC32 | 魔数+定长节点表+名字池+自建 CRC32 尾（src/snap.c） | 自定格式让树能整体落盘回放；diff 用 relpath 排序映射双指针比对 |
| winsock 手写 HTTP 服务 | 请求行/头/体解析、路由、静态文件、JSON 出入（src/webserver.c，无第三方库） | 一个 exe 自带界面，不用任何服务器软件；只绑 127.0.0.1，天然不给局域网开门 |

## 安全口径（写进代码的规矩）

- **删除只有回收站一条路**：SHFileOperationW + FOF_ALLOWUNDO 硬编码在 src/trash.c 唯一入口；`grep -E "DeleteFileW|remove\(|_unlink" src/` 必须 0 命中（run_tests 断言）。
- 网页删除前先弹确认框，写明"可还原"；🟡🟢 的删除/打开操作只接受**已扫描根目录之内**的路径，越权路径 API 直接拒绝（验收断言）。
- 扫描全程只读；被拒绝的目录计入"未知占用"显示，不隐藏。
- 空间数字**重新扫描前不更新**（删除后页面明说），避免"数字变了但其实没盘账"的假账。

## 目录

```
src/        C 源码（scan/plan/treemap/topk/dedup/rules/trash/snap/fsutil/webserver/cli_wargs…）
web/        网页三件套（index.html / style.css / app.js，原生无构建）
tools/      make_fixture.py（造 3014 文件基准树）/ fixture_check.py / accept_web.sh / run_tests.sh
tests/      冻结判卷：test_treemap.c / test_dedup_check.py / test_tiers_check.py / test_snap_check.py / test_plan_check.py
third_party xxhash（单头文件）；raylib/raygui 遗留文件（网页版不再链接，仅保留历史）
build.bat   cli | clean
docs/       taskbook_diskvision.md（任务书）
```

## 已知边界

- 全盘/快速扫描会遍历整盘元数据，盘大需要几分钟；**去重阶段要读文件内容**，第一次对整块 C 盘会比较久。
- 快速扫描按当前拍板固定为"C 盘减 C:\Windows\"，暂不含其他盘的常用位置（要别的盘用自定义）。
- 页面数字全部来自 C 内核 JSON；删除后需重扫才会更新（页面有明示）。
- 现场答辩可顺手演示：快速扫描 → 点开一张 🟢 卡 → 移到回收站 → 到系统回收站还原。
