## cmchen Sonar v2.2.1 · 磁盘空间管家（三平台）

**双击就能用的磁盘清理助手**：不用安装、不用联网，界面跑在程序自己的窗口里。
**所有删除只进回收站**（Windows=Recycle Bin、macOS=~/.Trash、Linux=XDG Trash——XDG Trash 是 Linux 桌面共用的回收站规范，文件管理器和第三方工具都认它），随时可还原；扫描全程只读——只看不动，一个字节都不改。
**排雷**：删完先别急着高兴，回收站本身还占着盘，清空回收站才谈得上真正释放空间。

### 下载（按平台选一份）
- Windows：`cmchen-sonar.exe`——下载后双击即可，界面已内置在程序里，不需要其他文件。
- macOS：`cmchen-sonar-macos`——`chmod +x cmchen-sonar-macos && ./cmchen-sonar-macos`（`chmod +x` 是给文件加"可执行"权限，少了这步 shell 会报 permission denied；未签名——没买苹果的开发者签名，系统不认识这个程序，首次可能要右键-打开）。
- Linux：`cmchen-sonar-linux`——`chmod +x cmchen-sonar-linux && ./cmchen-sonar-linux`（需要系统带 WebKitGTK 运行时——WebKitGTK 是 Linux 上的开源网页内核：WebKit 是 Safari 的引擎，GTK 是 Linux 桌面的图形工具库，合起来打包成 Linux 能用的那一版，程序靠它在自家窗口里画界面；运行时就是程序跑起来要依赖的那套库，桌面发行版一般都有）。

---

### 这一版做了什么（v2.2.0 → v2.2.1）

- **顶栏新增「🏗️ 系统架构」按钮，一页看懂整个程序**：点开一个弹层——四层架构图（界面只显示 / 服务只传话 / 内核只算数 / 宿主开窗口）、数据怎么流（扫描与删除两条流水线）、四条线程与「耗时的活绝不拿着锁干」的铁律、八个关键数据结构卡（arena 树、显式栈分帧、Top-K 堆、三级去重、squarified 树图、规则表整段匹配、删除状态机、AES 加密内嵌）、安全红线、构建与验收。内容出自 `docs/课程设计报告.md` 第三章并**按当前代码核准**（19 个接口、扫描帧预算 40ms，不再出现已裁撤的快照存档），随代码维护；Esc / ✕ / 点空白都能关，关闭后回到原来那一栏。
- **给按钮上了"死按钮"判据（断言 206 → 207）**：新增 `js_arch_wired`，钉死「按钮在、弹层在、接线真接上」三件套——原有的 id 对账只能抓"JS 找的 id 页面没有"，抓不到反方向（接线被删 = `on()` 静默跳过 = 点了没反应还不报错）。负向验证三项：摘掉按钮→红、注释掉接线→红、还原→绿；第二项首轮**没红**，暴露了「注释里的 `on(...)` 文本仍匹配正则」的假绿，改成检测前先剥注释才真红——绿必须是验出来的，不能是判据太松白送的。
- **真窗口实测**：应用窗口里 CDP 真点开弹层截两屏核对排版、几何自检（卡片完整落在视口内、正文可滚）、Esc 关闭与焦点还原全部通过。
- **发版账面整理**：版本号三处同步 2.2.1（`version_sync` 断言盯着）；修复 `frozen.sha256` 两处失真——v2.2.0 删掉的 `tests/test_snap_check.py` 留下死条目、v2.1.0 改过的 `tools/accept_ui.sh` 漏刷指纹，交付门禁 `sha256sum -c` 恢复全绿（判卷脚本本身是公开提交的合法修改，红的只是指纹没跟上）。

### 怎么验证（原样命令，任何一行不 PASS 就不该用这个版本）

```bash
bash tools/run_tests.sh     → ALL PASS assertions=207 skipped=0
bash tools/accept_web.sh    → WEB ACCEPT PASS (58)
bash tools/accept_ui.sh     → UI ACCEPT PASS
node tools/smoke_js.js      → SMOKE PASS
bash tools/bench.sh         → 扫描/去重计时 + 峰值内存（20,060 文件 ≈ 450MB 基准）
```

全量验收 207 条 = v2.2.0 的 206 + 新增 `js_arch_wired` 死按钮防线 1 条。

---

### 上一版（v2.2.0）的说明

见 [.github/release_notes_v2.2.0.md](release_notes_v2.2.0.md)（裁撤「跟上次比」、体检数据进导出、CI 两红复盘）。
