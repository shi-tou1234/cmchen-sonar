你是执行者，本文档是唯一任务来源；中途没人可问，拿不准的写进 BLOCKED.md（待裁决清单，随交付提交），跳过做别的。断了换会话：先读 PROGRESS.md 接着做别重做；每完成一项立刻更新。
这活为什么干：做一个 Windows 单进程桌面工具 DiskSight——扫目录、可下钻矩形树图、大文件排行、重复文件查找、三级清理建议、一键移入回收站，并用两次扫描的快照对比回答"这周谁吃掉了 30GB"。
让步顺序：算得对 > 不误删 > 功能全 > 好看 > 快。
「不许/只允许」违反即失败；「建议」有更好的路可以走，在 PROGRESS.md 记一句原因。

## 我替领导拍的板
- 默认扫描起点=当前用户主目录（猜的；代价小，路径栏可改）。
- UI 中文，字体固定 C:/Windows/Fonts/Deng.ttf（msyh.ttc 本机实测读不了）。
- node_modules 归黄灯（需人工判断），不算可自动清的绿灯。

## 界限
- 只允许在 D:\项目\作业 内新建/修改：src/ tools/ tests/ third_party/ docs/ build/ 及 README/PROGRESS/BLOCKED/.gitignore。其余一律只读；马哲/ 禁碰。
- 任务 0 定稿后判卷脚本冻结：tools/fixture_check.py、tests/ 下一切文件记 sha256 进 PROGRESS.md，交付时 git diff 必须为空。
- 顺手活点名：卸载器、清空回收站、动系统目录、加库——一律 BLOCKED.md 待裁决，不许直接做。

## 现状（2026-09-18 本机实测，标注除外）
- gcc：D:\mingw64\bin = 8.1.0 x86_64 posix-seh。实测可链接的编译命令：gcc -std=c99 -O2 -Wall -Wextra -Ithird_party/raylib/include src/*.c -o build/disksight.exe -Lthird_party/raylib/lib -lraylib -lopengl32 -lgdi32 -lwinmm -mwindows
- raylib 5.5 静态库在回收站里：D:\$RECYCLE.BIN\S-1-5-21-1374782341-101828978-371929392-1001\$R7DAX95\third_party\raylib\（include/ 与 lib/libraylib.a 都在），先拷到 third_party/raylib/。
- 实测过的 raylib 坑：①截图必须 RenderTexture→LoadImageFromTexture→ExportImage，LoadImageFromScreen 全黑；②校验函数名是 IsShaderValid 这类新名；③中文字体要请求全部码点（含 ASCII 32–126+全角标点），tools/font_cover.py 差集必须为空，漏字是静默画错。
- 判图用 Python 3.13+PIL+numpy（unique_colors≥3000 抓空图/纯色）；glob 在中文路径下返回空，改用 Path/iterdir；源码与产物一律 ASCII 名。
- 网络：curl 一律加 --ssl-no-revoke（本机代理吊销检查会掐）。GitHub raw 前缀 raw.githubusercontent.com 实测 200：raysan5/raygui/5.0/src/raygui.h=311372B；Cyan4973/xxHash/dev/xxhash.h=280084B。raygui 与 raylib 5.5 兼容性未验证（其 changelog 提到 raylib 6.1-dev）。

## 任务 0 · 环境核对（逐条跑，数字对不上就停，证据写 BLOCKED.md 最上面）
1. 拷回 raylib → 用上面的命令编通一个空 main，0 警告。
2. curl 下载上面两个头文件，字节数吻合，记 sha256 入 PROGRESS.md。
3. raygui 试验：写调 GuiButton 的最小程序，编得过、能出图→UI 用 raygui，树图/容量条仍自绘；失败→全手绘，PROGRESS.md 记结论，别死磕。
4. 最小程序调 SHFileOperationW(FO_DELETE|FOF_ALLOWUNDO) 把 ds_probe 开头的测试文件移入回收站（链接加 -lshell32），再用 powershell -c "(New-Object -ComObject Shell.Application).NameSpace(0xA).Items()|?{$_.Name -like 'ds_probe*'}" 找得到才算过。
5. PROGRESS.md 写 ≤10 行开工回执：目标/顺序/最大风险。

## 任务 1–8（按序做；2–7 都吃 T1 的树）
- T1 扫描与树：FindFirstFileExW 递归；FILE_ATTRIBUTE_REPARSE_POINT 过滤 junction/符号链接防死循环；拒绝访问目录记 denied 并计入"未知占用"；大小 64 位；每帧处理一批目录（≤5ms），边扫边长树+进度条。验收：tools/make_fixture.py 造 3000 文件三层树（指回上级的 junction、无权限目录各 1，总大小已知），exe --dump-json 后跑 tools/fixture_check.py：总大小/节点数/denied 数/被截断子树数 = 期望值。反向验证：注释掉 reparse 过滤→程序必须能因无限递归崩给你看→还原→绿。
- T2 矩形树图：squarified 布局写成纯函数（大小数组+父矩形→矩形数组），下钻/返回上级/悬停高亮。验收：C 单测手算两组——子矩形面积和=父面积（±1px²），行内长宽比 max(w/h,h/w)<2；--shot 出主图，判图 unique_colors≥3000。反向验证：喂一组故意不满足长宽比的数据→断言必须变红→还原→绿。
- T3 Top-K：自建定长 K 二叉小顶堆（不许拿 qsort 冒名）出 Top-20 大文件与大目录。验收：fixture 的 Top-20 名单与期望逐位一致；把生成器里一个文件改大 1 字节→名单必须跟着变（红→绿两段证据）。
- T4 去重：按大小分桶→xxh64 头尾各 4KB 抽样哈希→同桶再全量哈希；桶里只剩 1 个文件立即终止；硬链接按同卷号+文件索引去重。验收：fixture 埋"同内容 5 份一组 + 同大小不同内容陷阱一对"→输出恰好 1 组 5 个、陷阱不成组。反向验证：把陷阱改成同内容→必须成组。
- T5 三级建议：规则表=路径模式→级别/一句话说明/预计可释放量。绿灯只收可再生缓存（Temp、npm/pip 缓存、浏览器缓存等）；黄灯=node_modules、Downloads、大文档类需人工判断项；红灯=不建议动、只给定位说明。分段容量条：绿+黄+红+其余。无删除决策的小文件不进三灯。验收：fixture 里三档样本目录的大小各自出现在正确的档与预计释放数中。
- T6 回收站：绿灯项与重复组"进回收站"按钮都走任务 0-4 的 SHFileOperationW(FOF_ALLOWUNDO)，先弹应用内确认。grep -E "DeleteFileW|remove\(|_unlink" 在 src/ 必须 0 命中（只许测试自清理用）。验收：exe --trash <fixture 内路径> → 原位消失 + 任务 0 第 4 条的 powershell 命令能看到；传不存在的路径→退出码非 0 且不崩。
- T7 快照与 diff：树存/读自定义二进制（magic+版本+节点+CRC32）；两快照 diff 出各子树新增/消失/变。验收：扫 fixture→存 A→新增一个 10MB 文件→再扫→存 B→diff 恰为"新增 1 文件、父链各级大小差=10485760"；把 A 文件改 1 字节→加载必须报校验失败（红→绿）。
- T8 整合交付：路径框、盘符下拉、滚动列表、右键菜单、快照管理；README 写用法+各自建结构"是什么/为什么选它"（答辩底稿）。验收：超时 600 帧自动退出、日志 0 ERROR；主界面/树图/重复组三屏截图判图全过；全部测试绿；git push 成功。

## 规矩
- 作弊即失败：放松断言、删测试、把被测对象换成假的、|| true、skip>0；测试与断言数量只许 ≥ 上一版。
- 除任务 0 清单外不新增依赖；要加先写 BLOCKED.md。
- 同一条验收连败 3 次→记 BLOCKED.md 换下一项；结果比开工差→回滚该项并如实报告。「没做成但说清了」合格，「做了但更糟」不合格。

## 完成条件
1. tools/run_tests.sh 一条命令输出 ALL PASS（断言总数 ≥30、skipped=0）。
2. 约束完好：判卷脚本 sha256 未变、src/ 无永久删除 API 命中、马哲/ 未动、git 历史只增不改。
每条都要在对话里贴实际命令输出（含反向验证红→绿），只说"做完了"不算。BLOCKED.md 随交付提交，空的也写「无」。止损：跑满 25 个会话即停，如实报卡在哪、还差什么。
