# sonar_defense · cmchen Sonar 答辩演示稿

数据结构课程设计答辩用演示稿（19 页，含动画与逐页备注；封面不含个人信息与日期）。**迭代过程与每版所用模型见 [`迭代时间轴.md`](迭代时间轴.md)。**

## 先看这里（最终产物）

| 要什么 | 打开 |
|---|---|
| 演示稿（可编辑 PPTX，含动画 + 逐页备注） | [`../cmchen-Sonar-答辩演示-19页.pptx`](../cmchen-Sonar-答辩演示-19页.pptx)（2026-10-05 起：成品在 `docs/` 根目录，本文件夹只放过程文件） |
| 打印 / 预览 PDF | [`exports/sonar_defense_19_slides_20261007_103914_preview.pdf`](exports/sonar_defense_19_slides_20261007_103914_preview.pdf) |
| **每页截图（19 张 PNG，1920×1080）** | [`exports/slides_png/`](exports/slides_png/) |
| 逐页口播备注 | [`notes/`](notes/)（`total.md` 是 19 页全文拼接，供通读/配音） |

改版过程中的中间稿已按收尾要求清理，`exports/` 只留最新一版（**103914 · 2026-10-07**：数字对齐现行交付——断言 240→276、提交 98→101、版本 18→19、折线端点改"10-05 · 276"并抬升、发言稿 Top-10→20；quality final 门 0 错误、`svg_to_pptx` postflight/quality_gate 双通过、19 页全带备注；旧 211406 版按"只留最新"清理）；迭代过程与每版差异见 [`迭代时间轴.md`](迭代时间轴.md)。

> 重制流程（三平台同一份事实源，改页只改 `svg_output/`）：`svg_quality_checker.py <deck> --stage final --format ppt169 --json` →（19/19 通过）→ `svg_to_pptx.py <deck> --animation-config animations.json --animation-stagger 0.25` → `tools/deck_export_verify.ps1`（PowerPoint COM 出 PDF + 逐页 PNG）。

## 19 页结构

| 页 | 内容 | 页 | 内容 |
|---|---|---|---|
| 1 | 封面（应用图标 + 一句话口径；按要求不放个人信息与日期） | 11 | 技术二：三级漏斗找重复（含去重实拍） |
| 2 | 今天讲六段（表格式路线图） | 12 | 技术三：空间地图 squarified（含树图实拍） |
| 3 | C 盘红了那天（痛点 + 两类工具通病表） | 13 | 技术四：只找最大的 20 个（小顶堆） |
| 4 | 先看看别人做到哪了（6 个同类项目调研表） | 14 | 教训一：优化之前先测量（74% / 3× / 6.9×） |
| 5 | 我们不做清理器（对照 + 三条铁规矩表） | 15 | 教训二：判据本身也要被验证（反向验证表） |
| 6 | 界面实拍（一）：一屏看懂空间构成 | 16 | 怎么证明它真的能用（三层验收 + 断言演变） |
| 7 | 界面实拍（二）：三盏灯的判据表 | 17 | 这一路怎么走过来的（版本时间线 10 行） |
| 8 | 课本知识 → 项目落点（13 行表 + 完整架构实拍） | 18 | 用了哪些 AI 模型（如实记录） |
| 9 | 内核层里长着这些结构（八个结构块实拍） | 19 | 两句话与一个邀请 |
| 10 | 技术一：用显式栈给磁盘建树 | | |

数据一律取自 [`../../docs/课程设计报告.md`](../../docs/课程设计报告.md)，未新造事实；截图取自本机 v2.4.0 应用的真实运行画面。

## Directories

- `svg_output/`: 页源文件（SVG，本项目唯一事实来源）；改页改这里
- `svg_final/`: self-contained SVG visual preview; may be inserted manually as an SVG image, but PowerPoint Convert to Shape is unsupported
- `images/`: 7 张图（应用图标 + 6 张界面截图；`tools/deck_crop.py` 与 `tools/shot_deck_arch.py` 产出）
- `icons/`: project icon set — selected library icons copied in (via icon_sync.py) plus any custom icons you add; embedded from here at export
- `notes/`: speaker notes（18 页口播稿，含每页秒数）
- `templates/`: project templates（本机未用，走 free design）
- `live_preview/`: browser preview runtime files and history (lock.json, server.log, edits.jsonl, annotations.jsonl)
- `sources/`: source materials and normalized markdown
- `analysis/`: machine-extracted intermediate analysis (PPTX intake, image_analysis.csv) — the pipeline's canonical must-read source/asset facts
- `validation/`: cold workflow audit log, SVG quality reports, and PPTX postflight audit reports
- `exports/`: final native DrawingML pptx deliverables only (timestamped); `slides_png/` 是逐页 PNG，`*_preview.pdf` 是 PowerPoint COM 导出的 PDF
- `backup/<timestamp>/`: svg_output/ archive (always written in default-flow mode; safe to delete old timestamps)

## Canvas

- Canvas is determined during authoring and recorded in spec_lock.md (Default) or the first SVG (Quick).
- type/page: 1280 × 720（`ppt169`）
- Created: 20261002（v5：19 页，封面用应用图标、架构弹层完整截图）
