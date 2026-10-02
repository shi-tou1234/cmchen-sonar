# Spec Lock — cmchen Sonar 答辩演示

## communication

- audience: 数据结构课程设计的同学与任课老师；学过树、哈希、堆、树图这些概念，但没参与过真实工具的设计；关心的是"为什么这么选"而不是"怎么实现的"
- objective: 用一个真实项目的形态说明数据结构在解决真实问题时的取舍——先让听众认同问题，再看见产品，再理解四块技术选择，然后用两个踩坑证明工程判断力，最后如实交代版本历程与模型协作
- core_message: 这个项目不是"做了个清理软件"，而是"用数据结构把一个不敢做的操作变成敢做的"；性能和安全都来自可测量的判断，不是拍脑袋
- consumption_mode: presenter-led（现场 12.5 分钟答辩）；secondary：答辩后同学翻看补充
- primary_language: zh-CN
- delivery_context: presenter-led
- artifact_afterlife: 存档，同学课后可翻看参考

## canvas

- format: ppt169
- viewBox: 0 0 1280 720
- reading_mode: presentation

## narrative

- mode: custom
- mode_behavior: 六拍推进——痛点制造张力（含同类项目调研）→ 产品实拍先让听众看见东西 → 结构总览一张表再四块技术逐块展开（先摆朴素解法的代价，再说数据结构如何化解）→ 两个踩坑带来认知反转 → 验收用断言的严格程度换信任 → 版本历程与模型协作如实交代并收束到两句收获。页面标题写成推进动作的短句，不写标签式名词；技术页统一采用"代价 → 选择"的左对照结构。
- mode_references: narrative

## visual

- visual_style: custom
- visual_style_behavior: 沿用 sketch-notes 的暖调手绘线条语法（轻微手抖的轮廓、圆润形状、克制的点状装饰），但把载体从"教育手账"换成"工程现场笔记"：直线与直角优先于圆润，装饰稀疏，页面密度偏高，靠留白与细线分层。整体落在产品自身的暖纸 + 墨色识别上——演示稿看起来应当像这个产品自己长出来的。新增两件语言：细线框数据表（表头 paper-2、斑马行 surface）与真实界面截图（细描边、无投影）。纯二维，无投影。
- visual_style_references: sketch-notes
- rendering: custom
- rendering_behavior: 视觉由原生几何、文本、细线与项目自有截图构成；色块一律取自锁定的暖纸/墨色/金/灯色，不引入第二套调色。表格一律细线 + 淡底，不用重色块；截图裁自本机应用实际运行画面。
- image_source: user
- image_count: 7

## colors

- background: #F4EBD4
- secondary_bg: #EADFC0
- primary: #2A2114
- accent: #A97E24
- secondary_accent: #5F7A3C
- body_text: #3D3323
- surface: #FBF6E6
- line: #D6C8A4
- warning: #B4503C

## typography

- font_family: Microsoft YaHei
- title_family: Microsoft YaHei
- body_family: Microsoft YaHei
- mono_family: Consolas
- cover_title: 72
- title: 46
- page_title: 46
- section_title: 44
- subtitle: 30
- lead: 32
- body: 30
- annotation: 22
- table_head: 20
- table_cell: 19
- footnote: 18
- caption: 16
- data_mono: 28

## icons

- library: tabler-outline
- stroke_width: 2

## animations

- mode: sidecar
- file: animations.json
- behavior: 技术页按"代价 → 选择"顺序入场（entrance_fade / entrance_wipe），关键数字 emphasis_pulse 一次；封面与收尾克制；表头与页脚等 chrome 保持静态
- trigger_default: after-previous

## page_rhythm

- P01 封面：满版留白 + 左侧竖排大标题，右侧应用图标与三盏灯图例
- P02 目录：六行表格式路线图，节奏放慢
- P03 痛点：大字冲突句独占上半，页面最"吵"的一页
- P04 调研：六行数据表 + 三条结论，密集但结构整齐
- P05 立场：左右对照 + 下方三条规矩表
- P06–P07 产品实拍两页：图为主角，文字退到标注位；两页构图左右互换
- P08 结构总览：十三行对照表 + 右侧完整架构竖图，信息最密的一页
- P09 结构自述：通栏一张横图（八个结构块），页面留白最大的一页技术页
- P10–P13 技术四页：统一"代价 → 选择"结构，视觉重复、节奏稳定
- P14 教训一：上表下数字块，与技术页形成节奏切换
- P15 教训二：左表右案例时间线
- P16 验收：三层验收表 + 断言演变折线
- P17 时间线：十行版本表，左侧一条时间轴细线
- P18 模型：七行表 + 一行结语
- P19 收尾：两行大字 + 一行结语，留白最大

## pptx_structure

- mode: flat
