## cmchen Sonar v2.1.0 · 磁盘空间管家（三平台）

**双击就能用的磁盘清理助手**：不用安装、不用联网，界面跑在程序自己的窗口里。
**所有删除只进回收站**（Windows=Recycle Bin、macOS=~/.Trash、Linux=XDG Trash——XDG Trash 是 Linux 桌面共用的回收站规范，文件管理器和第三方工具都认它），随时可还原；扫描全程只读——只看不动，一个字节都不改。
**排雷**：删完先别急着高兴，回收站本身还占着盘，清空回收站才谈得上真正释放空间。

### 下载（按平台选一份）
- Windows：`cmchen-sonar.exe`——下载后双击即可，界面已内置在程序里，不需要其他文件。
- macOS：`cmchen-sonar-macos`——`chmod +x cmchen-sonar-macos && ./cmchen-sonar-macos`（`chmod +x` 是给文件加"可执行"权限，少了这步 shell 会报 permission denied；未签名——没买苹果的开发者签名，系统不认识这个程序，首次可能要右键-打开）。
- Linux：`cmchen-sonar-linux`——`chmod +x cmchen-sonar-linux && ./cmchen-sonar-linux`（需要系统带 WebKitGTK 运行时——WebKitGTK 是 Linux 上的开源网页内核：WebKit 是 Safari 的引擎，GTK 是 Linux 桌面的图形工具库，合起来打包成 Linux 能用的那一版，程序靠它在自家窗口里画界面；运行时就是程序跑起来要依赖的那套库，桌面发行版一般都有）。

---

### 这一版改了什么（v2.0.2 → v2.1.0）

- **界面动效借"一镜到底"的思路补了两段**（学的是 GitHub 上 feitangyuan/onetake 那套动效方法论：切换边界处必须有东西活过去并长成下一屏，否则再顺滑也只是换页）：
  1. **目录项长成眉标**：以前点左边目录栏，是旧栏目淡出、新栏目淡进来——两段各动各的。现在被点的那一项会**飞过去、缩进去，变成新栏目顶上那行编号眉标**（View Transitions 的共享元素过渡：同一个元素活过切换边界）。换了栏目但"你点的那一下"还在画面上，从哪来的看得见。
  2. **空间地图的"镜头拉出"**：下钻本来就有"放大镜推进"（被点的方块放大铺满画布再换内容）；但点面包屑回上层是硬切。现在回上层时新内容先摆在放大 1.5 倍的起始帧再收回原位——**推进和拉出成对**，进退是一个完整的运镜语言。
- **Top-K 补上单元测试（断言 186 → 213 的一半功劳）**：小顶堆是"最大 K 个"排行榜的承重结构，之前只有功能级验收（榜单对不对），没有针对它自己的边界测试。新增 `tests/test_topk.c`：K=0 全拒、K 大于文件数全收、满堆遇更小拒收、同 size 拒收（严格大于才换）、被挤出的项按所有权约定交还指针、排序结果"size 降序 + 同 size 路径升序"钉死顺序、排序不许改动堆本身（字节级比对）、512 个伪随机文件灌 K=8 的堆与 O(n·K) 慢速参照逐条对账；另带 `--bad` 反向验证——往正确答案里注错项，比对判据必须抓红。
- **修 CI 上的两处环境抖动**（v2.0.2 的 main 分支跑出过一次红灯、同一提交打 tag 又全绿——都是"固定等待等不满"）：真弹系统文件夹对话框的检查原先固定等 2.5 秒，应用窗口退出检查固定等 2 秒，云虚拟机慢半拍就误报。都改成轮询（最长 30/15 秒，等到即过），判定标准不变，只是不再跟机器速度赌运气。
- **修掉"窗口内真点"验收的一处假绿**：T9d 的 `debug_port_on` 原来只看应用日志里"申报了端口号"就判 PASS——那是意图不是现实，口没开它照样绿，后面的点击段一次没验成、总数却记满 13 条（实测真撞上过：WebSocket 连接被拒，`debug_port_on` 还绿着）。现在它直接探测调试口：`/json/list` 里必须真有页面才算 PASS；探不通整段按环境差异降级、**只按实际跑过的断言数记账**（如实报 `APPUI_CREDITS`，run_tests 按数收账）。CDP 的 WebSocket 连接也加了重连重试——全套验收连跑时浏览器进程在两步之间重启过一次导致的瞬态红灯，不再误报。T9c/T9b 同类的死记账一并改成实报实记。
- **版本号三处同步到 2.1.0**：exe 属性（`resources.rc` 数字组与字符串组）、界面页脚 `UI_VERSION`、README 当前版本，由 `version_sync` 断言盯着。

### 怎么验证（原样命令，任何一行不 PASS 就不该用这个版本）

```bash
gcc -std=c99 -O2 -Wall -Wextra -Isrc tests/test_topk.c src/topk.c -o build/test_topk && build/test_topk
bash tools/run_tests.sh     → ALL PASS assertions=213 skipped=0
bash tools/accept_web.sh    → WEB ACCEPT PASS
bash tools/accept_ui.sh     → UI ACCEPT PASS
node tools/smoke_js.js      → SMOKE PASS
```

第一行是新增的堆单元测试（正向 25 条 + 反向 2 条全过）；第二行全量验收 213 条断言——比上一版多的 27 条里，26 条是 topk 单测，另 1 条来自把真点击验收的记账口径算实（详见下一条）；后面三行分别是接口与页面、真点击删除、前端冒烟。

---

### 上一版（v2.0.2）的说明

见 [.github/release_notes_v2.0.2.md](release_notes_v2.0.2.md)（窗口按 DPI 换算、新手教程、版本号三处同步断言等）。
