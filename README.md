# DiskSight · 磁盘空间分析器（数据结构课程设计）

单进程 Windows 桌面工具：**扫目录 → 矩形树图看谁吃了硬盘 → Top-K 排行 → 重复文件去重 → 三级清理建议 → 一键移入回收站 → 快照对比回答"这周谁吃掉了 30GB"**。
算法与数据结构全部手写 C（C99 / MinGW-w64），画面 raylib 5.5 + raygui 5.0，**一个 exe 无子进程无网络**。

## 怎么跑

```bat
build.bat gui          :: 产物 build\dsight.exe，双击即用
build.bat cli          :: 无头验收入口 build\dsight_cli.exe（--dump-json / --dup-json / --tiers-json / --snap-* / --trash / --shot）
bash tools/run_tests.sh:: 一条命令全量验收（fixture 自动化，输出 ALL PASS assertions=N skipped=0）
```

验收钩子（环境变量）：`DS_ROOT` 扫描根、`DS_FRAMES` 自动退出帧数、`DS_SHOTS=前缀` 出三屏截图、`DS_HIDDEN=1` 隐藏窗口。

## 自建数据结构与算法（每个都是"是什么/为什么选它"）

| 结构/算法 | 是什么 | 为什么选它 |
|---|---|---|
| 目录树（arena+链式索引） | 节点存进动态数组，父子兄弟用 int 索引串联（src/scan.c） | 递归指针树在几十万文件下栈会爆；索引森林可序列化（快照直接落盘）、缓存友好 |
| 显式句柄栈扫描器 | FindFirstFileExW 逐目录压栈/弹栈，每帧 4ms 预算分批推进 | 单线程保持 UI 全程响应，无线程同步坑；junction/符号链接硬闸防无限递归（reparse 过滤，反向验证过） |
| squarified treemap | Bruls 经典分行，先归一像素面积再整数铺满（src/treemap.c 纯函数） | 长宽比<2 的可验证性质让"面积=大小"诚实可读；纯函数可手算单测（逐像素覆盖法验证铺满不重叠） |
| 定长 K 小顶堆 Top-K | 容量 K 的小顶堆全遍历取最大 K 个（src/topk.c） | 百万文件取前 20 是 O(n log K)，排序是 O(n log n)；不占额外内存 |
| 三级哈希分桶去重 | 大小分桶→头尾 4KB 抽样 xxh64→全量 xxh64，硬链接(卷号+索引)去重（src/dedup.c） | 99% 文件在第一级就被免费排除；抽样先筛避免大文件全量读，业内 jdupes/rmlint 同款流水线 |
| 开放寻址+链式哈希表（手写） | 槽链+精确键分组（dedup.c 内部） | 键=尺寸/哈希值天然 uint64；踩过的真坑：把槽链当同组会出假阳性，已按精确键分组并有陷阱对测试把关 |
| 规则表三级分类 | 路径模式→绿/黄/红灯，文件按最近匹配祖先归灯（src/rules.c） | 只有"存在删除决策"的对象进灯，是产品逻辑也是查表算法演示 |
| 快照二进制 DSNK + CRC32 | 魔数+定长节点表+名字池+自建 CRC32 尾（src/snap.c） | 自定格式让树能整体落盘回放；diff 用 relpath 排序映射双指针比对 |
| 码点全覆盖字体管线 | ASCII+全角区+CJK 基本区整表载入 Deng.ttf + font_cover.py 源码字面量差集闸门 | raylib 缺字是静默画错；用静态检查把"漏字"变红牌 |

## 安全口径（写进代码的规矩）

- **删除只有回收站一条路**：SHFileOperationW + FOF_ALLOWUNDO 硬编码在 src/trash.c 唯一入口；`grep -E "DeleteFileW|remove\(|_unlink" src/` 必须 0 命中（run_tests 断言）。
- 所有删除按钮先弹应用内确认框，写明"可还原"。
- 扫描全程只读；被拒绝的目录计入"未知占用"显示，不隐藏。
- 空间数字**重新扫描前不更新**（删除后 UI 明说），避免"数字变了但其实没盘账"的假账。

## 目录

```
src/        C 源码（scan/treemap/topk/dedup/rules/trash/snap/fsutil/render/gui_main…）
tools/      make_fixture.py（造 3014 文件基准树）/ fixture_check.py / font_cover.py / run_tests.sh
tests/      冻结判卷：test_treemap.c / test_dedup_check.py / test_tiers_check.py / test_snap_check.py
third_party raylib 5.5（本机源码自编静态库）/ raygui 5.0 / xxhash（单头文件）
build.bat   cli | gui | guic（验收用控制台版 GUI）
docs/       taskbook_diskvision.md（任务书）
```

## 已知边界

- GUI 交互（点按钮/输入框）由鼠标键盘完成，自动验收覆盖全部逻辑入口（CLI 与 GUI 同码路径）；现场答辩会请顺手点一轮"移到回收站→回收站还原"。
- 默认字体整表载入 21k 字形（约 1 秒、8192×4096 图集），换的是"任意中文文件名不画错"的确定性。
- 树图颜色是"唯一且确定"的哈希着色（可复现判图），不是按文件类型着色——美化在 roadmap。
