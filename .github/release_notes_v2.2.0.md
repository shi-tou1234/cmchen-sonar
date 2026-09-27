## cmchen Sonar v2.2.0 · 磁盘空间管家（三平台）

**双击就能用的磁盘清理助手**：不用安装、不用联网，界面跑在程序自己的窗口里。
**所有删除只进回收站**（Windows=Recycle Bin、macOS=~/.Trash、Linux=XDG Trash——XDG Trash 是 Linux 桌面共用的回收站规范，文件管理器和第三方工具都认它），随时可还原；扫描全程只读——只看不动，一个字节都不改。
**排雷**：删完先别急着高兴，回收站本身还占着盘，清空回收站才谈得上真正释放空间。

### 下载（按平台选一份）
- Windows：`cmchen-sonar.exe`——下载后双击即可，界面已内置在程序里，不需要其他文件。
- macOS：`cmchen-sonar-macos`——`chmod +x cmchen-sonar-macos && ./cmchen-sonar-macos`（`chmod +x` 是给文件加"可执行"权限，少了这步 shell 会报 permission denied；未签名——没买苹果的开发者签名，系统不认识这个程序，首次可能要右键-打开）。
- Linux：`cmchen-sonar-linux`——`chmod +x cmchen-sonar-linux && ./cmchen-sonar-linux`（需要系统带 WebKitGTK 运行时——WebKitGTK 是 Linux 上的开源网页内核：WebKit 是 Safari 的引擎，GTK 是 Linux 桌面的图形工具库，合起来打包成 Linux 能用的那一版，程序靠它在自家窗口里画界面；运行时就是程序跑起来要依赖的那套库，桌面发行版一般都有）。

---

### 这一版改了什么（v2.1.0 → v2.2.0）

- **裁撤「02 跟上次比」功能（整条链路删除）**：前端那一栏与目录项、`src/snap.c/h` 快照存档、`/api/snap-diff` 接口、`--snap-*` 命令行、以及对应的验收断言（共 7 条）全部移除；目录栏从 8 项变 7 项，栏目编号重排（清理建议→02、空间地图→03、重复文件→04、回收站→05）。**裁的是功能不是判据**——它原本是项目里唯一"记旧账"的部件（每扫一次写一份档案、每根留两份、超限不写、损坏自愈），维护成本高于课设收益；历史代码在 git 里随时可回看。连带影响照实说：自定义目录扫描的进度分母不再有"上次快照"可估计，退化为"已看 X 字节 + 实时速度"的不定进度（盘根仍用卷已用字节；这个退化本来就是快照不可用时的既定行为）。
- **每次扫描的"体检数据"进了导出**：扫描结束时内核记下用时（`report.scan.ms` = 目录树段、`total_ms` = 含找重复的总时长），导出的 Markdown 新增「体检数据」一节（扫描用时 / 总用时 / 整体速度 / 文件数 / 文件夹数 / 扫描合计），CSV 新增对应行——数字全部来自内核计时，前端只排版。验收的导出检查同步盯住这一节。
- **修掉上一轮 CI 的两个红（都是环境对抗，判定标准没松）**：
  1. 真弹系统文件夹对话框的检查在 runner 上撞过"消息发给了被系统重建过的旧窗口"——状态卡 waiting 到超时。改成**每几拍重新枚举对话框再投递**，直到状态离开 busy；最终断言（必须 picked / cancelled、路径必须正确）一条没改。
  2. **`api()` 网络错误就地兜底**（这条对用户也有意义）：页面里任何一个 `fetch` 被拒绝且没人接住，就会顶到全局钩子把**窗口标题**改成 `ERR:...`——高负载 CI 上一个轮询被重置就触发过，删除明明成功却被判失败。现在 `api()` 把网络错误转成 `ok:0`，各调用点走自己的"服务没响应"分支，轮询下一拍自然重试；**真实用户的窗口标题再也不会莫名变 ERR**。
- **验收账面继续算实**：接口与页面验收（accept_web）改为自己实报条数（`WEB_CREDITS=57`），run_tests 按数收账——快照断言删掉后账面立刻从 60 落到 57，不再有"账面 60 实际 57"。
- **版本号三处同步到 2.2.0**（`resources.rc` / `UI_VERSION` / README，`version_sync` 断言盯着）。

### 怎么验证（原样命令，任何一行不 PASS 就不该用这个版本）

```bash
bash tools/run_tests.sh     → ALL PASS assertions=206 skipped=0
bash tools/accept_web.sh    → WEB ACCEPT PASS (57)
bash tools/accept_ui.sh     → UI ACCEPT PASS
node tools/smoke_js.js      → SMOKE PASS
bash tools/bench.sh         → 扫描/去重计时 + 峰值内存（20,060 文件 ≈ 450MB 基准）
```

全量验收 206 条 = v2.1.0 的 213 − 快照相关 7 条（T7 快照对比 5 条 + 接口快照对比 2 条）。

---

### 上一版（v2.1.0）的说明

见 [.github/release_notes_v2.1.0.md](release_notes_v2.1.0.md)（一镜到底动效、topk 单测、真点击验收记账算实）。
