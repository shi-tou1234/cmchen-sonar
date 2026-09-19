# PROGRESS — DiskSight

## 开工回执（2026-09-18，任务 0 过后）
- 目标：纯 C + raylib 单进程磁盘分析器：扫描树→矩形树图下钻→Top-K→去重→三级建议→回收站→快照 diff→GUI 交付；验收全部走 fixture 期望值比对 + 反向验证红→绿。
- 顺序：T0 → T1(树，一切的地基) → T2/T3 → T4 → T5 → T6 → T7 → T8。
- 让步顺序：算得对 > 不误删 > 全 > 好看 > 快。
- 最大风险：①raygui 5.0 中文字体与图标烘焙的冲突（T8 前验证）；②treemap 整数铺满的边角 case（T2 单测盯死）；③判卷脚本一旦定稿就冻结，写之前要想透格式。

## 任务 0 记录（全部实测通过 2026-09-18）
- 0-1 ✅ raylib 5.5 静态库：回收站原库不存在（见 BLOCKED.md），改从官方源码 tag 5.5 用本机 mingw 自编：
  `build/rlsrc/raylib-5.5/src` 裸 `mingw32-make -j8`（注意：`PLATFORM=PLATFORM_WINDOWS` 老传法会生成悬空 `-D`，勿用）。
  产物 third_party/raylib/lib/libraylib.a（2,116,190B，sha256 见下）。空 main 0 警告、30 帧运行、Deng.ttf 加载正常、exit 0。
- 0-2 ✅ 头文件字节数与任务书一致并入库：
  - third_party/raygui.h 311,372B  sha256=9428525eef081eaec45f8fedbb68199bcbe876f2ce927d5e2a69e811a01ae3a9
  - third_party/xxhash.h 280,084B  sha256=b1726cff30e9371219737f41f558d2f722105bcf52050745b282bbf22ade8984
- 0-3 ✅ raygui 5.0 × raylib 5.5 试验：编得过、跑得通、RT 出图。**结论：UI 用 raygui，树图/容量条自绘。**
  已验证差异：v5.0 无 GuiBeginContainer/GuiEndContainer；GuiProgressBar 为 6 参 (bounds,textL,textR,*value,min,max)；
  默认字体只有 ASCII，中文需 GuiSetStyle(DEFAULT, TEXT_FONT, ...) 换 Deng（T8 实测）；编译加 -Wno-unused-parameter 保持 0 警告。
- 0-4 ✅ 回收站探针：SHFileOperationW(FO_DELETE|FOF_ALLOWUNDO)，需 CoInitializeEx + 全程宽字符路径
  （**cwd 含中文时 GetFullPathNameA 出来的 GBK 串再按 CP_UTF8 转会毁路径**——这是 T8 的硬约束）。
  实测输出 TRASHED ok / exit 0；powershell NameSpace(0xA) 列到 ds_probe_49460250.txt。
- 0-5 ✅ 本回执。

## 第三方指纹
- third_party/raylib/lib/libraylib.a（本机源码构建产物）sha256=8c62ae5c9b870ea21392bb6469e651052663533c383b6bb870aa656a893b5b98
- 源包 raylib-5.5 tag zip sha256=00e8a7c85f7a5221e56ee8e4e1c6642b773eae73d29379a91c8ac5149e803f42；官方 win64 mingw 预编译包（仅取头文件参考）sha256=fe8feda1b92fc02826e2d19c631d648fd0563b93b144893fe18140e9fe4fb6fd

## 判卷脚本冻结登记（定稿后追加，此后 git diff 必须为空）
- tools/make_fixture.py sha256=65ffede5aac1739c47d87a6db4c56724f262dbd990f3f2845ae254906b447e8d（2026-09-18 T1 定稿）
- tools/fixture_check.py sha256=e0106958da869f400d2bdb4a025557b111c0d27ac80d9a3079e4c0ecfd987be3（2026-09-18 T1 定稿）
- 备注：tests/fixture_data/ 是生成物（.gitignore 排除），期望值全部由冻结的 make_fixture.py 现场重算。

## T1 记录（2026-09-18 ✅）
- fixture：files=3014 dirs=95 denied=1 truncated=1 nodes=3110 total_size=17158140，digest=5b8256178764…
- 正卷：fixture_check 15/15 PASS（stats 6 项、root==total、双实现 digest、3 标记、top20 双表、逐文件大小对文件系统）。
- 反向验证 ✅：sed 注掉 reparse 过滤 → junction 自环使扫描失控，`timeout 8` 退出码 124；还原重编 → 15/15 全绿。
- 修过的真 bug：兄弟链表空位默认 0 回环、相对路径进不了 \\?\、min-heap 堆排方向、trunc 目录计数口径。

## 后续任务进度
- T2 ✅（2026-09-18）：tm_squarify 在像素面积域跑经典分支（沿短边铺条），整数铺满由"末格/末行吸收剩余"构造保证。
  单测 tests/test_treemap.c：caseA {6,6,4,3,3,2}@100×60 与 caseB {9,9,6,6,4,4,3,3}@150×90 面积和+逐像素覆盖+长宽比<2 全 PASS；
  tiny_exact 手算 2×1→两 1×1 PASS。--bad 反向验证：几何长尾 {512..1} 判据抓到红（geom_tail_red PASS）+注入畸形抓到红，bad 模式 exit 0。
  踩过的坑（都修了）：分行判据方向写反；横竖条方向与经典相反；ImageDrawText 需 GL 上下文→--shot 用隐藏窗口；
  判图颜色唯一性改由奇数乘子 mod 2^24 单射着色 → unique_colors=5560 ≥3000 PASS。
- T3 ✅（2026-09-18）：Top-20 逐位一致已由 fixture_check 的 top_files/top_dirs 两项覆盖（降序、tie 路径升序，与小顶堆 tk_sorted 同规则）。
  扰动红→绿：f00.dat 追加 5MB → 判卷 4 项 FAIL（top_files 首位=扰动文件、父链 's' 同步+5MB、total、digest 全对）→ make_fixture 重建 → 15/15 PASS。
- T4 ✅（2026-09-18）：dup_run 三级流水线。首版抓到真 bug：哈希槽链当同组（219 组假阳性，不同键冲突串一起），改"槽内精确键分组"后
  恰好 1 组 5 成员、陷阱不成组。反向验证：trap_a:=trap_b 内容 → 陷阱成组判卷必红（exit 1）→ make_fixture 重建 → DUP_CHECK PASS。
- T5 ✅（2026-09-18）：规则表=小写子串、取最深匹配；文件按路径命中归灯。fixture g=12288 y=30720 r=30720 other+三档=total 守恒。
  反向验证：把 green/npm-cache 改名 plainbox → green 少 4096 判卷红（exit 1）→ 还原 → PASS。
- T6 ✅（2026-09-18）：ds_trash_path 唯一删除入口（FOF_ALLOWUNDO 硬编码在 trash.c）；--trash 实测：原位消失+回收站 powershell 列到；
  不存在路径 exit 3 不崩；grep 'DeleteFileW|remove(|_unlink' 全 src/ 0 命中。
- 规矩（写进代码注释）：windows.h 与 raylib.h 永不同时包含（wingdi 的 Rectangle/GDI 函数与 raylib 类型冲突），GL 上下文经
  render.c 的 ds_glctx_begin/end 桥接；fsutil.h 强制 WIN32_LEAN_AND_MEAN；.bat 只许 ASCII 注释（cmd 按 GBK 读 UTF-8 会吞行）。

## 判卷脚本冻结登记 · 追加
- tests/test_treemap.c sha256=2cede696293ac1cc351f3554312f3b366b8ec1f820757cac2afee7ddaf821fd5（T2）
- tests/test_dedup_check.py sha256=03d81930983a0734d9f8f73928436a8d689d9ffa9bb8156b480cf27fafa680c3（T4）
- tests/test_tiers_check.py sha256=d4424b127554639c3ee77389f117f88927cc3a29c7c4b2f3d09b033542b354d6（T5）
- tests/test_snap_check.py sha256=2d0d7f5e3c3960fbbb07ed3f83ff369da16d7827b6119d7514b9c24bb164986f（T7）
  更正记录：T7 登记时此值曾写错（0a0c4dd1…，未实测照抄）；2026-09-18 T8 终检用 sha256sum 实测为 2d0d7f5e…，
  且 `git diff HEAD -- tests/test_snap_check.py`=0 证明文件自 T7 提交后未动过（改的是登记簿，不是卷子）。
- tools/font_cover.py sha256=448aa3c795f875730daddf6e851d511ce296742c7b7c074d0d7b1219b3bfa493（T8）
- tools/run_tests.sh sha256=397769513836f205f86fa05181ccc3f54f41c3874c6288821749a7adc5f28cf3（T8）

## T8 记录（2026-09-18 ✅）
- 字体：Deng.ttf 整表 21096 字形（ASCII+全角区+CJK 基本区+顿号/句号/·/×/—），8192×4096 图集；
  tools/font_cover.py 源码字面量差集闸门（自测：全角逗号放行、"→" 拦截）；非覆盖码点全部换掉（▸→>，…→...）。
- GUI：四视图（嵌套树图/重复组+白框定位预览/三灯+分段容量条/快照保存+对比）；删除一律弹应用内确认；
  单线程每帧 4ms 分帧扫描；windows.h 与 raylib.h 分 TU 规矩。
- 无头验收：DS_FRAMES=600 退出码 0、日志 ERROR=0；DS_SHOTS 三屏（main/tree/dup）RT 截图判图
  unique_colors 7749/7204/5321 全 ≥3000。
- tools/run_tests.sh：ALL PASS assertions=52 skipped=0（build2+font1+fixture15+treemap9+bad1+top2+dedup4+tiers5+
  trash4+snap5+shots4+gui3；含反向验证：treemap --bad、CRC 拒读）。

## T7 记录（2026-09-18 ✅）
- snap.c 二进制格式（DSNK magic+version+count+root+pool+stats 头 + 定长节点表 + 名字池 + 尾 CRC32 自建表）。
- 正卷：A→加 g/00/extra10m.bin(10485760B)→B→diff 恰为 added 1 条 + changed 3 条（""/g/g/00 各 delta=10485760）+ removed 0，test_snap_check 4/4 PASS。
- 反向验证：snapA 中间翻 1 字节 → --snap-info exit 5 报 CRC；无变化重扫 → diff 全空。

## 网页版重构 · 开工回执（2026-09-19，任务 0 完成）
- 理解目标：C 核心（scan/dedup/topk/rules/treemap/snap/trash）保留且测试不退化；UI 从 raylib 换成 C 内嵌 HTTP + 原生网页（blog-starter 米黄卡片风、报告阅读流、三灯四段人话）；新增三扫描模式；README 重写；推 GitHub。
- 顺序：T0 修 WIP→54 绿已提交(713a0dc)；T1 --plan 三模式+多根排除；T2 --serve+API+accept_web.sh；T3 web/；T4 run_tests 收尾+README+push。
- 最大风险：①多根扫描/去重合并改动 scan.c 波及现有 15 件 fixture 断言；②手写 HTTP 的 POST JSON 解析（中文路径 UTF-8）；③accept_web 的 trash 探针污染 fixture → 用探针目录+首尾清理防。
- 任务 0 实测：CLI 扫描根=位置参数（argv[2]，如 --dump-json <root> <out>）；DS_ROOT 仅为旧无头 GUI 钩子。
- 新基线 N0=54：`bash tools/run_tests.sh` → ALL PASS assertions=54 skipped=0（2026-09-19）。

## 任务 1 记录（2026-09-19 ✅）
- plan.c：full=GetLogicalDrives+DRIVE_FIXED（本机实测 C:/D:/E:/F: 四盘）、quick=C:\+排除 C:\Windows\、custom 原样回显。
- scan.c：scan_set_excludes（前缀=全路径相等或前缀+"/"，大小写不敏感，命中标记 trunc 不入栈）+ scan_progress 进度只读（供 serve 线程用）。
- 设计决定（书允许的更优路径）：多根=报告层循环单根 Scanner，不改 Scanner 内部为虚根——虚根会改 rel_path/dump-json/snap 格式，直接威胁冻结的 15 件 fixture 断言与快照格式；"系统可接 1..N 根"语义由 plan 层达成。
- tests/test_plan_check.py 5 断言（full 对 ctypes 真盘符 oracle、quick 排除、custom 中文回显、缺参拒绝、坏 mode 拒绝）。
- 反向验证：临时把 QUICK_EXCLUDED 改 { NULL } → test_plan_check 红（exit 1）→ 还原 → PLAN_CHECK_PASS 5（exit 0）。
- run_tests.sh 追加 T1.5 段：ALL PASS assertions=59 skipped=0（54+5，只增未减）。

## 任务 2+3 记录（2026-09-19 ✅）
- webserver.c：winsock 手写 HTTP/1.1（只绑 127.0.0.1，Connection: close）；端点 disks/plan/scan/status/report/trash/open；
  扫描在独立线程分帧推进（40ms 批），一把 CRITICAL_SECTION；报告门槛 phase=ready，重扫在锁内释放旧结果。
- 报告聚合：多根=循环单根 Scanner；Top-K 每根 20 合并取 20；去重跨根按 (size,hash) 精确合并（DupGroup 加 hash 字段），
  waste=大小×(成员数-1)；三灯按"命中模式结束处"聚合组卡，四段人话（rules.c 每规则 label/what/can_delete/consequence/how）；
  treemap=最大根首层 squarified（1000×600）。
- 坑与修复：①stats snprintf 超出 num[96] 被截断→512；②under_scanned_root 盘符大小写失配→根同步 lower_slash；
  ③dup waste 初版把组当文件算成 0→按成员总数；④accept_web 里 curl|python - 的 heredoc 抢 stdin→改为落盘断言。
- web/：index.html/style.css/app.js 原生三件套；米黄 #f8f0dd 纸质+衬线+圆角卡片+prefers-color-scheme+手动明暗；
  阅读流=总览(分段容量条+三色pills+空间地图)→Top20(文件/文件夹)→执行建议→三灯折叠卡(四段人话+按钮)→长期建议；
  🟢 移到回收站(确认弹窗)，🟡 打开位置(/api/open)，🔴 只读指引；模板节点带 data-field/data-mode 标记供验收。
- tools/accept_web.sh 14 断言全过：WEB ACCEPT PASS (14)。
- 反向验证：临时把 trash 路由改 /api/trashX → WEB ACCEPT FAILED: 3 → 还原 → PASS (14)。
- 红线 grep -rnE "DeleteFileW|remove\(|_unlink" src/ = 0 命中。

## 浏览器实测补记（2026-09-19，UI 走查）
- 真 Edge 实测全页面：页头/三模式入口/总览(分段条+pills+legend)/空间地图(treemap+tooltip)/Top20(双 tab)/执行建议/三灯折叠卡(四段人话+按钮)/长期建议 全部正确渲染。
- 抓到并修复 2 个真 bug：①serve_static 先判 MIME 后替换 /→/index.html，首页被当下载（浏览器"无标题"+下载弹层）；②app.js 页面加载时无"恢复已完成扫描"入口，报告区不出现。
- 顺手去掉 loadReport 的 scrollIntoView（把页头滚出视口）。
- 走查时误点了一次真「快速扫描」（C 盘元数据只读，已立即终止，无任何写入）。

## 任务 4 记录（2026-09-19 ✅）
- 旧 raylib UI 退役：src/gui_main.c、render.c/.h、font.c/.h 删除（git 历史可找回）；dsight.c 去 --shot 与 render.h；
  build.bat 收敛为 cli|clean（不再链 raylib/opengl/gdi/winmm，留 bcrypt/shell32/ole32/ws2_32），cli 目标同时产出 build\dsight.exe（双击即用）。
- run_tests.sh：删 build_guic/font_cover/T8 shots+frames/wiring 六段（只属旧 GUI），核心段原样，挂 T9 accept_web(14)。
- 新基线冻结 N=64：`bash tools/run_tests.sh` → ALL PASS assertions=64 skipped=0（2026-09-19 实测）。
- README 重写（小白向：是什么/三扫描/三盏灯/构建运行/数据结构表/安全口径/已知边界）；原字体管线一行随模块退役移除，
  新增 扫描计划+排除前缀 / 跨盘去重精确合并 / winsock HTTP 三行。
- BLOCKED.md 更新：本次无阻塞；历史两项已解决留档；写明请领导人手点回收站还原一轮。

## 领导反馈"扫描一半卡住"修复（2026-09-19）
- 病因实测复现：dup_run（去重，要读文件内容）整段握着全局锁，去重期间 /api/status 全部被堵——
  D:\项目 上页面冻结 17 秒（t=5..22 轮询全空），C 盘会更久，页面表现为卡死。
- 修复：去重挪到锁外逐盘跑，每盘完成持锁发布一次（roots_done 递增）；页面去重文案加"这一步最慢"与多盘进度。
- 修后实测：去重窗口内 /api/status 5/5 次 HTTP 200、约 1ms；ALL PASS assertions=64 skipped=0。

## 领导反馈"临时文件卡片墙看不懂"重构（2026-09-19）
- 病因：三灯按"每个命中目录一张卡"输出，真盘上几十个 temp 目录=几十张同质卡，文案还是同一段模板——学
  storage-analyzer 的"清理决策清单，不是全盘点"重做聚合。
- 服务端：类别卡=同一规则聚一张（label/size/files/places + 动态 what 第一句落实处：散落 N 处/合计/最大一处
  short_path(末3段) + human_size）；卡内 top 子项=该类最大 10 个具体目录(path/size/files)，其余 more_places/more_size 折叠。
- 前端：类别卡 summary=label·N处·合计；展开=动态分布+三段+「具体位置」逐行（绿:移到回收站/黄:打开位置/红:无按钮），
  more 行给"从大的下手"指引；rules.c 的 how 文案对齐新交互。
- 真盘实测（AppData/Local/Temp）：7 个 temp 目录+5 处 node_modules → 2 张卡；绿卡 what="散落在 7 处，合计约
  1.5 GB；最大一处在 …/Temp/Turn10Temp"（游戏残留 1.5GB，旧卡片墙完全看不出的大户）；暗色模式顺带确认正常。
- 回归：accept_web WEB ACCEPT PASS (14)、run_tests ALL PASS assertions=64 skipped=0。

## 领导指参考 63243（storage-analyzer 报告页）版式对齐（2026-09-19）
- 亲览参考页截图学版式：窄单列(≈760px)/总览=三列大数字+一根分段条+pills/Top=紧凑表格/执行建议=编号清单/
  三灯=一行卡(彩左线+约X GB+▸)/长期=bullets/无图例无统计小字无双页签。
- 我们页面照此重排（保留米黄纸风+暗色）：三模式入口压成一行 pill；总览卡重做(盘容量三数字来自 /api/disks
  按扫描根盘符匹配、分段条=pills=扫描构成、其他盘小条/文件统计/treemap 全折进「详细信息」)；
  Top20 双 tab → Top10 大文件夹单表(文件榜砍，重复文件由 dup 区管)；guide 大卡 → 一行 help-text；
  三灯区标题带「N 项 · 约 X」徽记；summary 只留 label+约X GB。
- accept_web 14 断言不动全过（三灯关键词/四字段标记/三模式入口均在静态 HTML）；run_tests ALL PASS 64。

## 领导令：加宽+动效+README 重写（2026-09-19）
- 版面 760→1080px 宽幅单列；全套 CSS 动效（零依赖）：卡片进场逐段浮现(rise 交错延迟)、悬停浮起+阴影加深、
  三灯展开箭头旋转过渡+正文下滑入场、排行/子项整行点亮、进度条动态斜纹+文案呼吸、pill/主题钮/输入框聚焦环、
  treemap 块悬停提亮；prefers-reduced-motion 全关。
- README 重写到当前真貌（宽幅+动效、类别卡两级聚合、互动细节、答辩演示动线）。
- 回归：accept_web WEB ACCEPT PASS (14)、run_tests ALL PASS assertions=64 skipped=0。

## 领导拍板三连：token+功能+小修（2026-09-19）
- 清理：主目录 54 个临时产物移回收站（迷宫/Godot 日志+地图实验残留）；仓库删 tools/font_cover.py 与 third_party/raylib+raygui（2.8MB 零引用）。
- CSRF 修复（领导拍板加 token）：启动 BCryptGenRandom 生成 32 位 hex token；SERVE 行带 ?t=；/ 与 /api/* 三通道校验
  （HttpOnly Cookie / X-Ds-Token 头 / query t=），无 token 403；accept_web 新增 token_issued+token_enforced 断言（14→16）。
- 新功能（领导圈选）：①跳过去重勾选（POST /api/scan skipDup，后台跳过 dedup 直出报告）②重复文件明细卡
  （每组折叠卡：首份「建议保留」、其余逐个移回收站）③执行建议卡「↻ 重新扫描」按钮（复用 lastScan）。
- 小修：pollStatus 失联提示（服务被关不再静默）；SetConsoleOutputCP(65001) 控制台 UTF-8；Top 榜 pagefile/hiberfil/swapfile.sys 标「系统文件，别动」。
- 回归：accept_web WEB ACCEPT PASS (16)；run_tests ALL PASS assertions=66 skipped=0（新基线 66）。
- 补充：重复文件组摘要带首份文件名；列表>50 组时注明"只展开最大的 50 组"。

## 领导拍板第三轮：下钻+回收站+缓存+文件流（2026-09-19 ✅）
- 去除空间地图（服务端不再输出 treemap；treemap.c 保留——冻结单测仍覆盖）。
- 目录下钻：/api/list?path=（abs_path 归一化→under_scanned_root(allow_root=1)→find_node_by_abs 逐段大小写不敏感下行→子项按大小降序 Top100，文件带三灯着色，含 parent 回跳）；前端「文件夹浏览」面板（面包屑+上一级+目录「打开」/文件「移到回收站」），入口=排行行/三灯子项/去重成员点击。
- 回收站：/api/recycle（SHQueryRecycleBinW 各固定盘）+ POST /api/recycle/open（shell:RecycleBinFolder）；报告新增 recycle_seen（ci_contains "$recycle.bin" 统计扫描内回收站内容）；前端「回收站」卡（系统占用+扫描所见+打开按钮）。
- 报告预构建缓存：report_build_locked 在扫描线程发布 ready 前（scanning 仍为 1，结果集独占）构建进 report_cache；/api/report 吐 strdup 快照——大扫描不再持锁现算。
- 实时文件流（领导圈选动画）：scan.c 加 12 槽环形名缓冲（handle_entry 推入）+ scan_recent()；status JSON 加 recent[]；前端进度卡逐条浮现渐隐。
- 排坑三件：①scan_full_path 首段=根名是相对路径→abs_of_node 统一换 abspath 前缀（top/去重/下钻全改）；②find_node_by_abs 盘符大小写→根同步 lower_slash；③curl 从工具 shell 发中文=GBK 字节（CFEE C4BF）——测试工具编码问题非产品 bug，浏览器 UTF-8 链路实测正常（页面输入 D:\项目 扫 13.6GB 成功）。
- 回归：accept_web 21 断言 PASS（新增 list_root/list_dup/recycle_ok/skipdup_ready/skip_dup_ok）；run_tests ALL PASS assertions=71 skipped=0（新基线 71）。浏览器实测：Temp/下钻/D:\项目 13.6GB 全通过。

## 领导令：全面体检+清理（2026-09-19 ✅）
- build/ 大扫除（约 146MB → 250KB 级）：raylib 时代全套退役物（rlsrc 76MB/raylib-src.zip 43MB/rlzip/raylib55.zip/probe*.exe/
  dsight_gui_console.exe/rl55.json/rg_*.txt/raygui_probe.png/scan.c.bak/ds_probe_*.txt）、一次性调试产物（t_probe.json 15.5MB/
  dump*.json/snap*.dsnk/ui_*.png/treemap_shot.png/pert.txt/gui_log.txt）、旧测试输出（rt_*/test_treemap.exe）全部移出；
  仅存 dsight.exe/dsight_cli.exe 当前产物。build.bat clean 规则补全（png/txt/bak/zip/rlsrc/rlzip）。
- 修 run_tests.sh T2 真 bug：`say "T2 treemap unit"gcc …` say 与 gcc 粘连同一行 → gcc 编译**从未执行**，T2 一直在跑
  build 里的陈旧 test_treemap.exe（本次先删该 exe 再修复，重编译后 9+bad 全 PASS 证实）。新指纹登记见下。
- 安全修复 under_scanned_root（webserver.c）：删除类路径先剥尾分隔符再比对，堵住 `"C:/"` 尾斜杠绕过
  allow_root=0 删除整根的越权；浏览类（allow_root=1）语义不变。ASCII 临时根五连冒烟：根(带/不带斜杠)400、
  子文件 200、根外 400、浏览根 200 —— SMOKE_PASS。
- 修 /api/list、/api/open 的 query 参数解析：原 `strstr(query,"path=")` 整段解码会把 `&t=token` 拼进路径
  （token 走 query 通道时 list/open 必 400）；新增 query_param() 按 & 分段定位+只解码该段。
- 效率：报告 Top-K 循环改"先比后建路径"（堆未满或大于堆顶才 abs_of_node），百万文件省百万次 malloc+拼路径，报告构建秒级→亚秒。
- web/：删 .treemap/.tm-item 死样式（服务端已不输出树图）；pollStatus 失联时进度条原地变淡而非假 100%；
  loadReport 冗余 add+remove hidden 收敛为单 remove。README：run_tests 66→71、accept_web 16→21、treemap 行注明"Web 版不渲染，仅单测覆盖"。
- 已知非问题（沿用第三轮结论）：curl 从工具 shell 发中文=GBK 字节是测试工具编码坑，浏览器 UTF-8 链路正常——
  本次冒烟用纯 ASCII 临时根规避后全部通过。
- 回归：run_tests.sh ALL PASS assertions=71 skipped=0（连跑三次稳定；中间一次 SOMETHING FAILED 系冒烟残留服务进程占端口，清进程后复绿）。
- 新指纹：run_tests.sh=e4ebe42fa2953cb4971d4baa2b7e1452e3ce8bedff20a1771593719cc6a5f55a、
  webserver.c=24c7cc753ec8ad01ae21dedd9bc610616dcbb6addaafe037bd2ddc0d95225c9a、
  app.js=49b71afbbf569c5462077a12cdd9f056928907dcc4f573eff20c807f4084128d、
  style.css=0c31b5984374df7c5ae442336185dd687cfd2b6e3ea1833330a61ed92dba5800、
  README.md=0f9ba8399ea8078e8df5e7c9d4facf5530809c00b5f99d1aae0a33248c749588、
  build.bat=928b27b1e7f58b06fdc2bc17019729ebb6f09454f4c5f588bcbcc3a5814086cc

## 领导令：UI「书房账本」全面升级（2026-09-19 ✅）
- 目标：更高级、更沉浸。视觉语言从「米黄纸工具页」升到「书房账本」：暖纸噪点材质（feTurbulence SVG data URI）+
  沉浸暗角、卡片顶缘鎏金线（hover scaleX 生长）、衬线大数字排版（Georgia/STZhongsong，编辑杂志风）、
  章节编号系统 00 开始体检～08 长期好习惯（kicker+延伸细线）、三张模式卡 hover 顶部强调条从左生长+箭头滑入+3D 微倾。
- 扫描舞台化：进度卡重构为舞台——78px 衬线大百分比 + 呼吸光晕（stage-glow）+ 鎏金流动条纹进度条 +
  「已看 N 个文件」+ 实时文件流渐隐蒙版；失联时大数字变淡不再假装在跑。
- 沉浸编排（app.js 尾部 IIFE）：IntersectionObserver 滚动逐卡进场（transform/opacity only，ease-out quart/quint/expo
  曲线族）；报告揭晓时三个大数字 countup 滚动（rAF ease-out-quart 900ms）+ bump 轻跳仪式感。
- 暗色「深夜书房」打磨（双轨 prefers-color-scheme + .dark-mode 同步）：三灯文字色全部提亮
  （green #63bd80 / yellow #d4a63f / red #e0715f / blue #82aac9，暗底对比度 ≥4.5:1 达 WCAG AA）、
  鎏金提亮 #c99c48；子卡层次=内衬加深至 rgba(0,0,0,.22) + 淡金描边 rim light rgba(236,224,196,.09)
  （tier-item 三边描边、左边保留灯色强调）；sub-row 虚线提亮可见。
- 无障碍与兜底：prefers-reduced-motion 全部静止内容直出；IO 注入 .reveal 才隐藏（JS 失效内容照常显示，fails-open）；
  只动 transform/opacity 保证合成器动画。
- 视觉验证：agent-browser 明/暗两轮截图（总览大数字、三灯子卡、重复文件建议保留标签、分段条）全部正常；
  暗色修复后绿/黄/红文字清晰可读、子卡与父卡层次分明。
- 回归：run_tests.sh ALL PASS assertions=71 skipped=0（含 T9 web_accept 21 断言；style.css 字面 prefers-color-scheme、
  app.js 字面 api/report 等静态断言均保留）。
- 新指纹：style.css=da5819d8657df15059b68035780d1b2042afa748362e578d033144c1e40ca777、
  index.html=46dce5fb47f8efc48240b1d059297160b0bf752ccc0c52583164d2b6ac885314、
  app.js=abfac78b7dbc5a5b389fbec6a10aec149e239b78cc6e8868042c48e49378c2a3
