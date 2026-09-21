## 第九轮 · 把同类项目借来的东西做进代码（2026-09-20，领导拍板五项）
领导从候选里选了五件（"搬移+Junction"这轮不碰）。逐件配断言 + 反向验证，断言 143 → **171**。

| 批次 | 做了什么 | 关键点 | 验收 |
|---|---|---|---|
| ① 扫描体验 | 速度 + 剩余时间；总览顶部扫描结语 | `etaText`/`speedSample` 做成纯函数（喂假数据单测）；结语不把绿灯与重复文件相加（会重叠虚报） | `eta`/`speed` 单测、`#ov-conclusion` 非空 |
| ② 占用者指名道姓 | 删不掉时报出进程名 + PID（Restart Manager，**只查不杀**，运行时 LoadLibrary，链接器不用改） | 顺带修一个真分类错误：被独占锁住时 `SHFileOperationW` 回的是 Win32 码 0x20 而非 DE_*，原来被归成含糊的 `fail`，现在归 `busy` | `holder_named`（真锁一个文件再删；反验：掐掉查询 → 红） |
| ③ 重复文件整组 | 「整组只留一份」逐份走后台删除、被占用的跳过、给回执 | 保留第一份永不动 | 新脚本 `accept_dup.sh`（真点两下 + 磁盘复核 5 份→1 份） |
| ④ 导出结果 | Markdown / CSV | 数字仍来自内核 JSON（前端只排版）；CSV 带 BOM；点击后有回执（下载静默失败用户不会知道） | 导出内容段落断言 + 反验：掐空内容 → 红 |
| ⑤ 跟上次比 | 每次扫完自动存快照（每根一组，只留这次与上次）；新栏目「02 跟上次比」 | 排榜：排除根、同票更深优先、祖先/后代不重复列；`DS_SNAP_DIR` 供验收把快照关进 build/ | `snap_baseline`/`snap_diff`（含重叠检查）+ 界面一栏必须有话说；反验：掐掉保存 → 红 |

**这一轮抓到的四个真 bug**：① `-mwindows` 的 stderr 不进日志 + stdout 块缓冲 → 调试看不见，改成把诊断做成接口字段（mismatch/loadfail）；② 换根扫描被误判成"全没了" → 给上一次也留一份 `.prev.root`；③ 快照目录从来没建成功（`SHCreateDirectoryExW` 在此进程不生效）→ 自己逐段 `CreateDirectoryW`，建不出来就不写；④ 验收脚本竞态：提交后立刻轮询会读到上一次的 ready → 先看 `started:1` 回执。

# PROGRESS · cmchen Sonar 界面改版记录

## 第十四轮 · 主题揭示覆盖卡片区 + 栏目切换提速（2026-09-21，领导实测反馈）
- **现象**：切主题时「跟上次比」那张卡是"啪"地整块变色，而页面其它地方是圆形扫过来的。
- **根因**：上一轮给内容区加了独立快照名（`fade-slot`，为栏目切换服务），于是主题过渡时这块被从
  **整页快照**里拆成了独立层，走的是浏览器默认的交叉淡入淡出 —— 圆形扫的是 root 层，它不在里面。
- **修法**：主题过渡期间把这个名字撤掉（`html.ds-vt main.page, html.ds-vt .side { view-transition-name: none; }`），
  让卡片与目录栏回到整页快照里，跟着圆形一起被扫过。栏目切换那套（`ds-vt-panel`）不受影响。
- **顺手**：栏目切换提速 —— 出 `.26s→.16s`、入 `.34s→.22s`，方向位移 `14px→10px`，降级关键帧 `.34s→.24s` 同步收短。
- **补一条机制断言**（就是这次回归的点）：主题过渡时内容区的 `view-transition-name` 必须是 `none`；
  实测输出 `vtNameInTheme: "none"` —— 以后谁再给它加独立快照名，这条会红。
- **forge.bat 加友好提示**：exe 还在运行（窗口开着）时，链接只会给一句 `Permission denied`，看着像代码坏了。
  现在先查进程并打印 `BUILD_FAILED: cmchen-sonar.exe is running - close its window, then build again.`
- 验收：`bash tools/run_tests.sh` → `ALL PASS assertions=182 skipped=0`；冻结指纹 9/9 OK


## 第十三轮 · 主题照搬 blog-starter + 从其他项目借来两条（2026-09-21，领导交办）
- **主题切换整体对齐 blog-starter**（`src/components/control/ThemeIcon.astro`）：
  · 状态改成 `html[data-theme="dark|light"]` 三态（dark / light / **system**）+ 跟随系统变化；CSS 里 16 条
    `body.dark-mode` 改成 `html[data-theme="dark"] body`，媒体查询改成"只有用户明确选过 light 才压住"
  · 补上 starter 有、我们原来缺的两处：**`themeSwitching` 防重入锁**（连点不叠过渡）、揭示期间冻结元素级颜色过渡
  · 图标三态（sun / moon / system）；Shift+点击＝回到"跟随系统"（不改变默认行为，只留个出口）
  · 验收补一条真点断言：点一下换主题、再点一下还原（`ui_accept` 里 `theme:[light,dark,light]`）
- **从 D:\项目\ 其他项目借来两条**（详见报告 §8.6）：
  · 串口/js/pure.js → 新增 `web/pure.js`：六个纯函数抽成"浏览器 + Node 双模"（human/speedSample/etaText/
    ovConclusion/exportMd/exportCsv），Node 直接可测；`embed_assets.py` 的内嵌清单同步加上它（漏加＝exe 白屏，
    这条也进了冒烟检查）
  · 串口/tests/smoke.js → 新增 `tools/smoke_js.js`：语法 + **app.js 用到的每个 id 与 index.html／动态创建／
    内嵌清单三方对账** + 纯函数已知用例。它防的两类我们**各踩过一次**（`toplists` 残留、`#rescan` 被删），
    反向验证过：改坏一个 id 立刻红（`theme-btnX`）
- 验收：`bash tools/run_tests.sh` → `ALL PASS assertions=182 skipped=0`（新增 T9g 前端冒烟 10 条）；冻结指纹 9/9 OK


## 第十二轮 · 长习惯进侧栏 + 树图与灯对齐 + 过渡只动内容区（2026-09-21，领导交办）
- **长期好习惯**：从正文最底挪进**目录栏下方**（`side-notes`，常驻可见），四条压成三条短句；窄窗口自动收起。
- **空间地图配色对齐三盏灯**（两处）：
  ① 填色改成**灯的本色 + 透明度**（`fill: var(--tm-hue); fill-opacity`）——原来是把灯色混进纸色，出来的绿跟三盏灯不是一个绿；
  ② **文件夹也按「里面最主要的档」上色**：C 侧走一遍子树、按大小取占比最大的那一档（每目录预算 2 万节点，超出标 `approx`），蓝灰只留给"里面没什么可清"的文件夹。原来根下面全是文件夹，一律中性色 → 地图上根本看不到"能不能删"。
- **栏目切换过渡改成"只动内容区"**：内容区拿到快照名 `fade-slot`（旧的淡出退开、新的按方向淡入），**目录栏 `side-slot` 动画关掉**钉住不动。原来整页（root）一起位移 14px，连左侧固定的目录栏都跟着跳，看着一顿一顿的。
- 顺手修：测试原来靠样式类 `tm-dir` 找文件夹——文件夹开始按档上色后那个类不再唯一（`ui_accept`/`app_ui_accept` 立刻报红）。给方块加 `data-dir`/`data-agg` 语义标记，测试改认角色不认样式。
- 验收：`bash tools/run_tests.sh` → `ALL PASS assertions=172 skipped=0`（新增一条"文件夹的档"抽查：fixture 的 red/yellow 目录必须分别报对应档）；冻结指纹 9/9 OK；三张文档配图已按新配色重拍。


## 第十一轮 · 仓库根目录修正（2026-09-20，领导交办）
- 上一轮把整个项目**移进「数据结构设计/」子目录**再提交，那是本地按课程分文件夹的整理习惯；
  而 `homework` 这个仓库本身就是这门课的仓库，**根目录应该是 `src/ web/ tools/ …`**。
- 处理：本地仓库根移到 `数据结构设计/` 下（`git rev-parse --show-toplevel` 现在就是它），
  远端 `main` 换成一个「项目在根」的提交——历史保持线性，父提交仍是 `728344f`（v1.4.0 那次）；
  中间那个「移进子目录」的提交留在本地分支 `backup-nested-layout` 里做安全网。
- 推送用 `--force-with-lease`（远端当时确实还停在我上一个提交上，租约校验通过）。
- 验收：`bash tools/run_tests.sh` → `ALL PASS assertions=171 skipped=0`（改布局不影响构建与验收：
  工程内所有路径都是相对的），冻结指纹 9/9 OK。


## 第十轮 · 栏目结构精简 + 空间地图三色区分 + 文档重写（2026-09-20，领导交办）
- **栏目合并**：「三盏灯」与「执行建议」合成一栏「03 清理建议」（结论 + 依据 + 位置 + 怎么删，一栏读完）。
- **按需面板**：「文件夹浏览」改名为「这一层的清单」，不进目录栏（`panel-ctx`）——从空间地图/清单点进来，带 ✕ 关闭。验收里加了新规矩：**按需面板必须真有代码能打开它**，否则就是用户永远看不到的孤儿栏目。
- **常驻底栏**：「长期好习惯」移出栏目（`lt-always`），永远显示在当前栏目下面。
- 目录栏 10 项 → **7 项**（00 开始体检 / 01 总览 / 02 跟上次比 / 03 清理建议 / 04 空间地图 / 05 重复文件 / 06 回收站）+ 扫描时的 LIVE。
- **空间地图配色**：目录改冷蓝灰（结构），三档灯用暖色并提高饱和度（黄灯最浅混得最多）——原来全是暖色淡彩，黄灯与目录褐几乎分不开；文案里写的"蓝灰是文件夹"这才名副其实。
- **修一个真 bug**：合并栏目时把「↻ 重新扫描」按钮一起删了 → `$("rescan")` 为 null → 整个脚本抛异常（四个界面验收全红）。按钮补回合并后的栏目，并给所有可选元素赋值加保护（`on()` 拿不到就跳过，不让一行异常带走整个页面）。
- **文档**：代码精读手册重写为「数据结构与算法视角」（15 个结构 × 用它做什么/为什么/原理/优化了什么/别的语言怎么做 + 20 条答辩问答）；课程设计报告补栏目结构、阅读流与配色依据；README 按新栏目重写并补上五项新功能。
- 收尾：`bash tools/run_tests.sh` → `ALL PASS assertions=171 skipped=0`；冻结指纹 9/9 OK；截图（树图/跟上次比/清理建议）已换新。


## 第四轮 · 侧栏改文章条目格式 + 课程设计报告重写（2026-09-20，领导口头交办）
- ① 侧栏样式：从"分类胶囊按钮"改成归档页里**具体文章条目**那一套——左边一列编号（像日期列），中间标题 +（悬停时 `grid-template-rows 0fr→1fr` 展开的）一句话说明，右边一枚计数徽标（像 `#分类` 小标签）；悬停＝行底色变金 + 标题变色/缩进半格/加粗（和文章条目一致），选中＝鎏金左边线 + 底色 + 标题加粗。侧栏宽 172→188px 以容纳摘要行。窄窗口只收起摘要、保留标题。
- ② 同类项目调研（GitHub API，中英文各查数轮）：英文侧 winirstat 4083★/MangoDisk 2923★/SpaceSniffer 2039★ 等；中文侧 WindowsClear 1118★/pinkbin 1370★/一键清理 1058★ 等。结论：可视化只有树图与旭日图两派（我们选树图且自实现）；速度天花板在"直读 NTFS MFT"（WizTree/omni-search）；中文项目偏"一键清理与针对性瘦身"，英文偏"可视化与分析"。
- ③ **WindowsClear 的三条启发**（写进报告 1.3 与 9.2）：搬移+Junction（不删也能腾空间，且不违反我们的回收站红线）、Restart Manager 查占用者（把"被占用"升级成"是 chrome.exe 占着它"）、二次扫描缓存 + 速度/ETA。
- ④ `docs/课程设计报告.md` **从零重写**（700 行，九章）：选题背景与同类调研 / 需求分析 / 总体设计（架构、模块表、线程模型、17 个接口）/ 数据结构与算法逐项展开（目录树、显式栈、堆、三级去重、规则表、squarified 树图、DSNK、手写 HTTP、加密内嵌、删除流水线）/ 界面设计 / 测试与验收（断言演变 52→143、反向验证表、对抗测试）/ **开发历程按 47 次提交逐条还原**（五个阶段 + 踩坑表）/ 已知边界 / 总结与展望。
- 收尾：`bash tools/run_tests.sh` → `ALL PASS assertions=143 skipped=0`；`sha256sum -c frozen.sha256` 9/9 OK；截图换成新版侧栏。

---

# PROGRESS · 第三轮 · 侧栏动效对齐归档页 + 空间地图视觉重做（2026-09-20，领导口头交办）
- 三条要求：① 侧栏动效做成 `D:\项目\blog-starter` 归档页那种；② 侧栏变窄；③ 空间地图参考开源项目重做（原来看丑）；④ 栏目之间的过渡太生硬。
- ① 侧栏：抄了 blog-starter `ArchiveExplorer.astro` 的 chip 套路——胶囊 + 右侧计数徽标、hover 右移 2px、选中填鎏金渐变、0.3s ease。徽标数字**全部来自接口**（总览=总量、三盏灯=三档之和、执行建议=条数、空间地图=当前层总量、文件夹浏览=N 项、重复文件=N 组、回收站=占用、扫描中=实时百分比）。
- ② 侧栏 206px → **172px**；窄窗口下徽标自动收起。
- ③ 空间地图：对着 **d3-hierarchy 官方文档**（`paddingInner`、`paddingOuter`、squarify 默认黄金比、`treemapResquarify` 为动画而生）和 **data-to-viz 树图指南**（标注别超过三层、优先标最高层、超过两三层就上交互）重做：淡彩纸色（类别色 22% 混纸色）、留缝、圆角、发丝描边、名字左上/大小右下、悬停时其余块退到 38%、下钻改成"被点那格放大到铺满画布再换内容"。**缝是用纸色描边画的，方块面积一点没动**——所以接口与面积断言一字未改。
- ④ 栏目过渡：改用 **View Transitions**（和主题切换同一个 API）：旧的淡出并朝来路退开、新的从对应方向淡入，按目录顺序判断上下方向（`--vt-shift`）；不支持的环境退化成原来的关键帧。
- 新验收：`hoverOn/hoverOff`（悬停高亮必须生效也必须退掉）、下钻仍要"面包屑变了 + 新层有方块"、`nav_panels`（54）。
- 收尾：`bash tools/run_tests.sh` → `ALL PASS assertions=143 skipped=0`；截图换成新版。

---

# PROGRESS · 目录栏与单栏布局

## 第二轮 · 目录栏 + 一次只显示一栏（2026-09-20，领导口头交办）
- 目标：不再是一条长卡片流滚到底，改成侧边目录栏，点哪一项只显示哪一栏。
- 改动：`web/index.html`（`.shell` 网格 + `#nav` 目录栏 + 每张卡加 `panel` 类，栏目 id 全部保持原样）、`web/style.css`（目录栏样式 + `.panel/.active` 显示规则 + 窄窗口横排）、`web/app.js`（`showPanel/updateNav/goPanel`，扫描/下钻/关闭/退出的接线，hash 路由）。
- **修掉一个真 bug**：`startScan()` 里还留着上一版删掉的 `"toplists"`，点界面上的扫描按钮会直接抛异常（验收一直用 `--root` 先扫好，从没点过界面按钮，所以没暴露）。现在补了"真点一次自定义扫描"的验收。
- 新验收：
  - `tools/accept_web.sh` → `nav_panels`：每个 `data-panel` 都要有同 id 的栏目、不许重复、不许有栏目没进目录栏（accept_web 51→54）。
  - `tools/uitest_cdp.py` → `NAV_JS`（逐项点：可见栏目恰好一个、就是它指向的那栏、高亮跟随、**编号对拍**、灰栏目点了必须有提示）+ `SCAN_JS`（真点界面扫描：进过"扫描进行中"、扫完回总览、侧栏出现"重新扫描"）；删除流程开头也改成"先点开三盏灯这一栏"。
- 反向验证（红）：① 导航项指向不存在的栏目 → `AssertionError: 导航项指向不存在的栏目：['recycleX']` → `FAIL nav_panels` → `WEB ACCEPT FAILED`；② 两个导航项指向同一栏 → `有重复的导航项` → 变红；③ 把「三盏灯」指到「执行建议」→ `UITEST_FAIL`（编号对拍抓到：目录栏写 02，栏目里写 03）。全部还原后 `UI ACCEPT PASS`。
- 收尾：`bash tools/run_tests.sh` → `ALL PASS assertions=143 skipped=0`；截图 `docs/img/treemap.png` 已换成带目录栏的新版；报告补了第四节「界面布局与导航」。

---

# PROGRESS · 空间地图（treemap 上界面）

## 开工回执（任务 0 核对后，2026-09-20）
- 理解的目标：把已写好但没被调用的 squarified treemap 接到成品上——新增 C 侧 `/api/treemap` 接口，界面把「占用排行 Top 10」那张卡换成「空间地图」（面积＝大小、颜色＝能不能删、点着下钻），并补断言、反验、报告素材。
- 顺序：任务 1 接口 → 任务 2 界面 → 任务 3 报告素材（界面没接口画不出来，所以接口先）。
- 任务 0 核对：`bash tools/run_tests.sh` → `ALL PASS assertions=119 skipped=0`（与任务书一致，本会话内实测，未改动任何代码）。
- 冻结指纹：`frozen.sha256` 已存（src/treemap.c、tests/*.py tests/*.c、tools/fixture_check.py、tools/make_fixture.py、tools/accept_ui.sh）。
- 最大风险：① 前端改了不重建 exe 就看不到效果（web/ 加密内嵌，必须 `forge.bat cli`）；② 树图接口要复用 handle_list 的全部守卫，漏一个就是越权读盘；③ 断言「长宽比 < 2.01」在极端大小分布下可能不成立，要拿真实数据实测，不成立就如实报告。

## 偏差记录
- 任务书写的是 `sha256sum ... tests/*`，`tests/fixture_data` 是目录会让 sha256sum 报错，改成 `tests/*.py tests/*.c`；另外按「规矩」把 `tools/accept_ui.sh` 一并纳入指纹（它不许动）。
- 任务书写的「聚合」是按数量封顶（n=30）。实测发现仅按数量不够：极端分布下末尾小项会被整数取整挤成 0 面积（12KB 的目录在图上看不见）。**在接口层加了「布局后复查 + 把最小的并进其余后重排」**（算法本体 src/treemap.c 一行没动）。见下面的策略修正。
- 任务书写的断言「面积 >0 的矩形长宽比 < 2.01」经实测**不成立**：tests/test_treemap.c 的 `--bad` 用例自己就写着"几何长尾序列 squarified 不收敛于 <2"，真实数据里也有 2.28 （fixture 的 green 目录，占 25% 面积的大块）。改成两条更诚实的判据：真实块**面积误差 ≤5%**（实测 8 个目录最大 2.80%）＋大块长宽比 <3（实测最大 2.28）。判据详情见 tools/test_treemap_api.py 的文档串。

## 进度
- [x] 任务 1 C 侧接口 `/api/treemap`：守卫链照抄 handle_list；布局用 tm_squarify（父矩形 1000×600）；tier 用 rules_tier_for_path（与清单面板同一套）；聚合块参与布局。
- [x] 任务 1 验收脚本 `tools/test_treemap_api.py`：11 类数值判据 + 六种坏响应的 `--selftest`；接进 accept_web.sh（51→53）与 run_tests.sh（T9e，断言数 119→142）。
- [x] 任务 2 界面：`#toplists` → `#treemap`（04 · 空间地图），SVG 画方块、悬停浮层、Tab/回车、面包屑、根切换、图例、18ms 交错入场；退化矩形不画不报错。
- [x] 任务 2 真点击：uitest_cdp.py 加空间地图步骤（点文件夹方块 → 面包屑必须动 → 抓 build/uitest_treemap.png），失败即 UITEST_FAIL。浏览器模式与应用窗口模式都跑。
- [x] 任务 3 报告素材：`docs/课程设计报告.md`（新建，攒稿）+ `docs/img/treemap.png`。
- [x] 反向验证：① 接口 —— `--selftest` 好响应零失败、六种坏响应全红；② 界面 —— 把 app.js 里请求路径改成 `/api/treemapX` → `UI ACCEPT FAILED`（"空间地图里一个方块都没有"），还原后 `UI ACCEPT PASS`。

## 策略修正（实测抓出来的，已改）
- 第一版合并规则：只要"其余"桶被挤成 0 面积，就把最小的真实块并进去。
- 实测反例：验收目录 temp 里有个 6 字节的 note.txt，布局容不下它 → 让位的却是 17.6% 的 sub 文件夹。
- 改成：**只有"其余"桶自己够大（≥1%）才值得再并真实块；几字节的碎屑桶挤没了就算了**。判据同步改成「看不见的字节 < 1%」。
- 加了一条"窄目录"专测（build/tm_probe，4 子项含 6 字节碎屑）：现在画出 big1.bin、big2.bin、sub 三块，看不见的字节 6/510030。

## 收尾验收（2026-09-20）
- `bash tools/run_tests.sh` → `ALL PASS assertions=142 skipped=0`（含 T9e 树图接口与真点击；app 模式与浏览器模式都在跑）。
- `sha256sum -c frozen.sha256` → 9 个文件全 OK（src/treemap.c、tests/、tools/fixture_check.py、tools/make_fixture.py、tools/accept_ui.sh 一字未动）。
