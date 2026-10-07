# Design Spec — cmchen Sonar 答辩演示

## I. Communication & Production

- **Project**: cmchen Sonar 磁盘空间管家 · 数据结构课程设计答辩（12 分钟）
- **Primary language**: zh-CN
- **Canvas**: `ppt169`（1280 × 720，viewBox `0 0 1280 720`）
- **Reading mode**: `presentation`（现场投屏讲述为主，同学课后翻看为辅）
- **Page count**: 19
- **Content strategy**: 以 `sources/答辩发言稿.md` 的五段推进为骨架，扩充为六段（问题 → 产品 → 结构与算法 → 教训 → 验收 → 历程），其中“结构与算法”用两页总览（课本知识落点表 + 内核层结构自述）打底，全程从 `../../docs/课程设计报告.md` 取材：同类项目调研表、课本知识落点表、三级去重实测、反向验证表、断言数演变、版本时间线与 AI 模型使用说明均来自报告原文，数字一律照抄不改
- **Speaker Notes**: enabled（`notes/` 逐页备注，供答辩现场照读）
- **Custom Animations**: enabled（`animations.json`：技术页按"代价 → 选择"顺序做入场，关键数字做强调；封面与收尾克制）
- **Narration Audio**: disabled
- **Image source**: `user`（应用真实界面截图 5 张，采自本机 v2.4.0 实际运行；本机安装禁用 AI 生图，不使用网络搜图）

## II. Narrative Spine

- **Mode**: `custom`（mode_references: `narrative`）
- **Behavior**: 六拍推进——① 现场痛点制造张力（C 盘红了、清理软件误删 + 同类项目调研）；② 产品实拍，先让听众看见东西；③ 结构总览一张表，再四块技术逐块展开（先摆朴素解法的代价，再说数据结构如何化解）；④ 两个教训带来认知反转（O(n²) 被实测推翻、判据本身要被验证）；⑤ 验收用 276 条断言的严格程度换信任；⑥ 历程与模型如实交代，收束到两句收获。

## III. Visual System

- **Visual style**: `custom`（visual_style_references: `sketch-notes`）
- **Behavior**: 沿用 sketch-notes 的暖调手绘线条语法（轻微手抖的轮廓、圆润形状、克制的点状装饰），载体是"工程现场笔记"：直线与直角优先于圆润，装饰稀疏，页面密度偏高，靠留白与细线分层。整体落在产品自身的暖纸 + 墨色识别上。新增两件语言：**表格**（细线框、表头纸面次层、斑马行极淡）与**真实截图**（细描边、无投影，像贴在账本上的照片）。纯二维，无投影。

## IV. Typography

- **font_family**: Microsoft YaHei
- **title_family**: Microsoft YaHei
- **body_family**: Microsoft YaHei
- **mono_family**: Consolas（技术术语、数字、路径等需要等宽对齐的场合）
- **Sizes（px）**:
  - cover_title: 72
  - page_title: 46
  - section_title: 44
  - lead: 32
  - subtitle: 30
  - body: 30
  - data_mono: 28
  - annotation: 22
  - table_head: 20
  - table_cell: 19
  - footnote: 18
  - caption: 16
- **Role rationale**: 新增 `table_head` / `table_cell` / `caption` 三个角色——本稿含 10 张数据表，表内文字必须比正文小一档但仍在投影上可读；`data_mono` 继续承担路径、大小、复杂度与断言数量。

## V. Colors

| 角色 | HEX | 说明 |
|---|---|---|
| background | `#F4EBD4` | 暖纸，产品主背景 |
| secondary_bg | `#EADFC0` | 纸面次层，用于卡片底与表头 |
| primary | `#2A2114` | 暖墨，标题与主线 |
| accent | `#A97E24` | 金，用于强调、引导线与"黄灯"语义 |
| secondary_accent | `#5F7A3C` | 绿灯色，"安全 / 可自动清理"语义 |
| body_text | `#3D3323` | 正文 |
| surface | `#FBF6E6` | 抬升面板 |
| line | `#D6C8A4` | 分隔细线与表格线 |
| warning | `#B4503C` | 红灯色，"危险 / 删除"语义 |

body_text 对 background 对比度约 11:1，远超 4.5:1 下限。表格斑马行用 `#FBF6E6`（surface），与背景同为暖纸族，不引入第二套调色。

## VI. Icons

- **Library**: `tabler-outline`（stroke_width: 2）
- 仅用于语义提示（目录树、漏斗、时钟、硬盘、盾），不做装饰性堆砌；三盏灯一律用色点 + 文字，不依赖颜色单独承载语义。

## VII. Page Visualizations

| Page | Family | Template | Usage |
|---|---|---|---|
| P11 | chart | 三级横向漏斗 / 分级筛选示意 | 去重三级流水线的通过量递减 |
| P16 | chart | 断言数演变折线（52 → 276） | 防线的增长，非装饰曲线 |
| P17 | chart | 版本时间线 | 19 个版本 → 101 次提交 |

其余页面为定性排版、原生几何与数据表，不绑定图表模板。

## VIII. Image Resource List

| Filename | Dimensions | Purpose | Type | Layout pattern | Crop Policy | Acquire Via | Status | Reference |
|----------|------------|---------|------|----------------|-------------|-------------|--------|-----------|
| app_icon.png | 256x256 | P01 封面：应用自己的图标（产品的脸） | Icon art | `#P1-03 独立摆放，与三盏灯图例同列` | fixed | user | Existing | 程序自带图标 `assets/app_256.png` 原样置入 |
| app_overview.png | 1400x762 | P06 磁盘总览实拍：证明界面真的存在、数字真的来自内核 | Screenshot | `#P1-02 右侧对齐三行标注，图占左侧主体` | fixed | user | Existing | 本机 v2.4.0 运行截图（Fixture 4514 文件 / 19.6 MB；页脚版本随程序同步） |
| app_tiers.png | 1200x1089 | P07 清理建议实拍：三盏灯与五段文案的真实形态 | Screenshot | `#P1-05 竖向长图贴左，右侧表格对齐同一基线` | fixed | user | Existing | 同上，绿灯卡展开态 |
| app_arch_layers.png | 1710x2138 | P08 系统架构实拍（一）：四层各管一段 + 数据怎么流 | Screenshot | `#P1-04 右侧竖图，与左侧课本知识表同高` | full | user | Existing | 同上，「系统架构」弹层解除限高后整卡截取（内容完整） |
| app_arch_ds.png | 1710x896 | P09 系统架构实拍（二）：关键数据结构与算法八块 | Screenshot | `#P1-01 通栏横图居中，下方一行结论` | full | user | Existing | 同上，同一弹层的「关键数据结构与算法」节 |
| app_dups.png | 1100x998 | P11 去重结果实拍：三级漏斗的产出（1501 组，最大 5 份同内容） | Screenshot | `#P1-05 贴右，与左侧漏斗形成“因 → 果”` | fixed | user | Existing | 同上，重复文件列表页 |
| app_treemap.png | 1200x1089 | P12 空间地图实拍：面积等于大小的视觉证据 | Screenshot | `#P1-05 竖向长图贴左，右侧三步说明与坑位警示` | fixed | user | Existing | 同上，顶层布局（6 块） |

## IX. Content Outline

### Slide 1 — cmchen Sonar
- **Audience move**: 5 秒内知道这是什么、谁做的、属于哪门课
- **Content**: 标题 cmchen Sonar · 磁盘空间管家 · 数据结构课程设计；汇报人 李铭晨 / 2511060124 / 电子2501班；一句话 看看磁盘被什么吃掉了，哪些能放心删；三盏灯图例
- **Layout**: 左侧竖排大标题与身份信息占左半，右半为硬盘线稿与三盏灯图例
- **Motion suggestion**: 标题 enter，硬盘图标 static

### Slide 2 — 今天讲六段
- **Audience move**: 给观众一张带页码的路线图，降低后面的认知负担
- **Content**: 表：六段（问题 / 产品 / 结构与算法 / 教训 / 验收 / 历程）+ 页码范围 + 每段一句话
- **Layout**: 表格式目录，六行等高，页数列用等宽字体
- **Motion suggestion**: 无（路线图一次给全）

### Slide 3 — C 盘红了那天
- **Audience move**: 用亲身经历建立痛点共识，把"清理软件"变成可信的反面教材
- **Content**: 大字冲突句「只剩 8G，它说能清 12.7G」；我点了那个按钮，桌面文件全没了；问句 它凭什么敢这么说？；表：两类工具的通病（一键清理型 / 啥都不敢动型 / 我们的定位）
- **Layout**: 上半大字冲突句与问句，下半三行对照表
- **Motion suggestion**: 冲突句 enter，问句 emphasize

### Slide 4 — 先看看别人做到哪了
- **Audience move**: 用调研证明选题不是拍脑袋，并预告技术取舍的来处
- **Content**: 表：6 个同类项目（项目 / 星数 / 语言 / 一句话 / 我们借了什么）+ 三条结论
- **Layout**: 6 行调研表占上半，下方三条结论横排
- **Motion suggestion**: 无（信息页，一次给全）

### Slide 5 — 我们不做清理器
- **Audience move**: 给出项目的独特立场，让听众重新理解这个项目的价值
- **Content**: 左右对照——清理器"我替你决定删什么" vs 分析师"账本摊给你看"；表：三条铁规矩（规矩 / 落在哪里 / 怎么保证）
- **Layout**: 上半左右对照，下半三条规矩表
- **Motion suggestion**: 对照栏先现"我们"一侧，规矩表依次 enter

### Slide 6 — 界面实拍（一）：一屏看懂空间构成
- **Audience move**: 让听众看见真实产品，把抽象描述落到具体界面
- **Content**: 磁盘总览实拍（19.6 MB / 4514 文件 / 156 文件夹 / 四段构成条 / 本次可清）；右侧三条标注
- **Layout**: 左侧大截图，右侧三行标注，底部一行口径说明
- **Motion suggestion**: 截图 enter 后标注依次 enter

### Slide 7 — 界面实拍（二）：能不能删，是算出来的
- **Audience move**: 把"三盏灯"从口号变成可检验的规则
- **Content**: 清理建议实拍 + 表：四档判据（灯色 / 什么算这一档 / 程序的动作）+ 幽灵路径脚注
- **Layout**: 左侧长图，右侧四行判据表，下方脚注一行
- **Motion suggestion**: 无

### Slide 8 — 课本里的结构，在这里是承重墙
- **Audience move**: 把整门课的知识点与项目一一对上，这是本场最"数据结构"的一页
- **Content**: 表：13 行"课本知识 → 在这个项目里的落点"（动态数组/链表/栈/哈希表/堆/遍历/排序/字符串匹配/贪心几何/二进制格式/位运算/HTTP/对称加密）+ 系统架构实拍；结语 换了它哪个承诺就塌
- **Layout**: 左表 13 行，右侧系统架构竖图
- **Motion suggestion**: 表 enter 后架构图 enter

### Slide 9 — 内核层里长着这些结构
- **Audience move**: 用程序自己的话再确认一遍“这些结构是真的在跑”，把上一页的抽象表格落到具体模块
- **Content**: 应用「系统架构」弹层的“关键数据结构与算法”八块（arena 树 / 显式栈 / 小顶堆 / 两幕去重 / squarified 树图 / 规则表整段匹配 / 删除状态机 / AES 内嵌），每块标注源文件；结语 每个都有单测或断言盯着
- **Layout**: 标题 + 一行说明 + 通栏横图 + 一行结论
- **Motion suggestion**: 图 enter 后结论 enter

### Slide 10 — 技术一：用显式栈给磁盘建树
- **Audience move**: 让听众理解递归与显式栈的取舍差异
- **Content**: 目录天然是一棵树（arena 数组 + 孩子-兄弟索引）；表：递归 vs 显式栈（怎么写 / 风险 / 能否随时暂停）；三道安全闸（reparse 硬闸 / 排除回收站 / 权限失败计数）
- **Layout**: 左侧树形示意，右侧对照表，底部三道闸一行
- **Motion suggestion**: 树 enter 后"代价"行 emphasize

### Slide 11 — 技术二：三级漏斗找重复
- **Audience move**: 让听众抓住这个项目最漂亮的设计——把昂贵的判断推迟
- **Content**: 三级横向漏斗（大小分桶 99% 出局零 I/O → 头尾抽样每文件 8KB → 全量哈希 xxh64）；表：三级各自的做法与读盘量；重复文件实拍
- **Layout**: 上部漏斗条，左下三级表，右下实拍图
- **Motion suggestion**: 一级先出，二级强调"只读 8KB"，三级最后出现

### Slide 12 — 技术三：空间地图，面积必须等于大小
- **Audience move**: 展示算法与直觉的碰撞，并让听众记住诚实性优先
- **Content**: 空间地图实拍；squarified 三步（权重归一 / 贪心分行 / 整数精确铺满）；坑：取整让极小块算出 0×0，并进「其余」重排；复杂度 排序 O(n log n) + 布局 O(n)，只画一层
- **Layout**: 左侧实拍图，右侧三步说明与坑位警示带
- **Motion suggestion**: 树图 enter，坑位 emphasize

### Slide 13 — 技术四：只找最大的 20 个
- **Audience move**: 用最小的一页说明"数据结构不是炫技，是省"
- **Content**: 表：全排序 O(n log n) / O(n) 内存 vs 定长小顶堆 O(n log K) / O(20)；大字 n·log K；堆的示意；同大小按路径升序保证输出可判卷
- **Layout**: 左表右示意，中间一个等宽大数字
- **Motion suggestion**: 无

### Slide 14 — 教训一：优化之前，先测量
- **Audience move**: 制造认知反转，把"工程判断力"立成项目亮点
- **Content**: 表：以为的问题 → 实测结果 → 真相（O(n²) 假设被早退推翻 / 瓶颈不在读内容）；两个数字块 74% 与 3×；成果行 20k 文件 0.54s→0.21s、C:\Program Files 5.80s→0.84s（6.9×）
- **Layout**: 上半"以为 vs 实测"表，下半两个数字块与成果行
- **Motion suggestion**: 74% 与 3× 依次 emphasize

### Slide 15 — 教训二：判据本身，也要被验证
- **Audience move**: 展示严谨性，说明"通过测试"不等于"测试有用"
- **Content**: 表：反向验证三例（reparse 硬闸拆掉 → 15 项变 124 项 / debug_port_on 只看日志 → 假绿 / 幽灵路径 33 → 0）；结尾漏洞案例（路径结尾空格：校验头看到带空格的怪目录，执行头 Windows 自动剥空格变成扫描根）
- **Layout**: 左表右案例，案例用三步时间线
- **Motion suggestion**: 后果一步 emphasize

### Slide 16 — 怎么证明它真的能用
- **Audience move**: 用验收的严格程度换信任
- **Content**: 表：三层验收（一条命令全套 / 单项深挖 / 反向验证）；断言数演变 52 → 276 的折线；一句话 只有磁盘上的字节说了算
- **Layout**: 上部三层验收表，下部演变折线
- **Motion suggestion**: 折线 enter

### Slide 17 — 这一路怎么走过来的
- **Audience move**: 用版本时间线说明项目是真的长出来的，而不是一次性交付
- **Content**: 表：10 行版本时间线（版本 / 日期 / 一句话 / 断言数）；页脚 101 次提交 · 19 个版本 · 断言 52 → 276
- **Layout**: 全宽时间线表，左侧一列画时间轴细线
- **Motion suggestion**: 表按行依次 enter（呈现"一路走来"的推进感）

### Slide 18 — 用了哪些 AI 模型（如实记录）
- **Audience move**: 如实交代协作方式，把"谁写的"与"谁能进门"分开
- **Content**: 表：七行阶段 → 模型（立项 Qwen 3.8 Flash / 底层 DS v4.1 Flash、Mimo v2.6 Flash / UI 总规划 Kimi K3 / UI 与架构重构 GLM 5.3 Flash / 网络加固 GLM 5.3 / 文案 Qwen 3.5 9B 本地 / 图标 GPT Image 2.5）；结语 模型各管一段、人管全局
- **Layout**: 表居中偏左，结语一行加重
- **Motion suggestion**: 无

### Slide 19 — 两句话，和一个邀请
- **Audience move**: 收束价值并把主动权交回给听众
- **Content**: 收获一「性能」是需要证据的词；收获二「安全」不是功能，是底线；结语 欢迎下来亲手删一个文件试试
- **Layout**: 两行收获居中放大，下方结语一行
- **Motion suggestion**: 结语最后 enter

## X. Speaker Notes

- **Policy**: 逐页写入 `notes/01_*.md` … `notes/18_*.md`；风格为口语化讲述，可直接照读
- **Total duration**: 约 12 分钟（18 页；数据表页可快讲，技术页放慢）
- **Purpose**: 答辩现场提示节奏与关键数字（99%、74%、6.9×、276 条、101 次提交）
- **Content**: 每页备注含"这一页要说的话"与"衔接下一句"，术语首次出现处补一句白话解释
