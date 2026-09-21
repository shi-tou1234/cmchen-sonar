## cmchen Sonar v2.0.1 · 构建修复版

**如果你拿到的 v2.0.0 构建失败（"全部报错"），这版就是修那个的。** 功能与 v2.0.0 完全一致，只动了构建与编译期严格性。

### v2.0.0 为什么编不过

一类"**本地只警告、云端当错误**"的问题——这个工程历史上已经踩过两次（提交信息里写着"云端 gcc 15.2 隐式声明为错误; 本地 8.1 仅警告故未发现"），这次又漏了三处：

1. `webserver.c` 里残留了一个 Windows 专属的本地 `abs_path()`（用 `GetFullPathNameW` + UTF-16 转换）——移植到平台层时漏掉了它，而它既没 include `windows.h` 也没 include `fsutil.h`，于是本地只是"隐式声明"警告、照常编过；云端 GCC 直接报错，POSIX 更是编不出来。**更糟的是它返回的指针是从 int 截断出来的，是实打实的未定义行为**（也就是说 v2.0.0 里凡是走这条路的绝对路径都可能已经坏了）。同一文件里还有 4 处同类残留一并修掉（`_strdup`、`GetDiskFreeSpaceExW`、`_stricmp`/`_strnicmp`、`GetModuleFileNameW`）。
2. `scan.c` 用了 `tolower` 却没 include `ctype.h`。
3. `plat_win.c` 的线程返回类型用了 `unsigned`，与 `LPTHREAD_START_ROUTINE` 的 `unsigned long` 类型不兼容（GCC 14+ 把 `-Wincompatible-pointer-types` 当错误）。

顺带修掉三处只会在 macOS/Linux 上炸的问题（本机编不到，靠逐行核对头文件找出）：`trash_posix.c` 用 `strncasecmp` 却没 include `strings.h`；`plat_posix.c` 的 `P_TRACED` 在 `sys/proc.h` 里；`plat_posix.c` 会把 FIFO/设备文件当成 0 字节文件收进来（注释写着"不算文件"但代码没做）。

### 防止再犯：让本地构建和云端一样严格

- `forge.bat` 新增 `STRICT`：把隐式声明、指针从 int 截断、隐式 int 全部**升成错误**——本地编不过，就不用等云端告诉你。
- `Makefile` 用同一组 `-Werror`（POSIX 侧编不过就立刻炸，而不是悄悄编出一个坏的二进制）。
- `forge.bat` 的工具链改成"硬编码路径不存在就回退 PATH"，找不到时明确报错（原来路径不对的症状是"每条测试都失败"，极难定位）。
- 验收新增一条常驻断言：**平台无关的文件里不许出现任何 Win32 专属符号**。只查 include 是不够的——这次漏掉的那个函数恰恰没有 include `windows.h`。
- Windows 全量验收：`ALL PASS assertions=184 skipped=0`（新增 1 条符号级断言）。

---

## cmchen Sonar v2.0.0 · 磁盘空间管家

**打开就能用的磁盘清理助手**：单个可执行文件（约 0.4MB）、不用安装、不用联网。**Windows / macOS / Linux 都能用，内核是同一份。**
**所有删除只进回收站**，随时可还原；扫描全程只读。

### 下载

- 附件 `cmchen-sonar.exe`——Windows 下载后双击即可，界面已内置在程序里，不需要其他文件。
- macOS / Linux **这个 Release 没有附二进制**（云端 CI 只编 Windows 产物）：在仓库根目录跑一次 `make`，就得到 `build/cmchen-sonar`，`./cmchen-sonar` 启动，界面用系统默认浏览器打开。Python 3 只在跑 `make check` 验收时需要，运行程序只要一个 C 编译器编出来的那个文件。

### Windows 用户：这版要不要升级？

**建议升。** 这一版修掉了三个会真的把服务弄死的缺陷（下面有复现路径）：扫描进行中关页面会崩、刷新一下页面服务就永久失联、监听端口不释放导致后续请求挂到 30 秒超时；另外"找重复文件"这一步改成了多线程并行，明显变快。界面与功能没有缩水，安装方式也没变——还是一个 exe、双击。

---

### 这一版最重要的变化：macOS / Linux 也能用了

原来整个工程只为 Windows 写（Win32 + winsock + WebView2）。这一版把它拆成两层：

- **平台无关的核心**：scan / plan / dedup / snap / rules / 回收站流水线 / purge / topk / treemap / webserver / dsight / crypto / pathutil。
- **平台层**：`src/plat_win.c`｜`plat_posix.c`、`trash_win.c`｜`trash_posix.c`、`pickdir_win.c`｜`pickdir_posix.c`、`appwin_win.c`｜`appwin_posix.c`，靠 `#if DS_OS_WINDOWS` 各编一份。接口全在 `src/plat.h`——**这是全工程唯一允许出现平台分支的地方**。

有一条自动断言盯着这个分层："与平台无关的那些文件，一个 Windows 头都不许 include"。这条约束值得单独说：**在 Windows 上本地怎么编都看不出来**，只有真在 Linux / macOS 上编一遍，才能证明分层没被破坏。

各平台的行为：

| | Windows | macOS / Linux |
|---|---|---|
| 构建 | `forge.bat cli`（单 exe + 图标 + 内嵌加密界面） | `make` → `build/cmchen-sonar`；`make check` 跑 POSIX 侧验收 |
| 界面 | 程序自己的窗口（系统自带 WebView2 内核） | **系统默认浏览器**打开界面（见下） |
| 回收站 | shell 的 `FOF_ALLOWUNDO` | **freedesktop.org Trash 规范** |
| 谁占着它 | 系统 Restart Manager | `lsof` |
| 选择文件夹 | 系统原生对话框 | macOS 用 `osascript` 调 Finder；Linux 用 `zenity`，退而求其次 `kdialog`；都没有则给一句人话让用户手填 |

- **回收站（POSIX）**：把文件移到**同一个盘**的回收站目录，并**成对**写 `info/<name>.trashinfo`（百分号编码的原始路径 + 删除时间）——只移文件不写 info，文件就成了"系统界面看不到、也还原不了"的孤儿，所以写 info 失败会把文件**搬回去**。跨设备的路径**直接拒绝**：规范允许实现退化成"拷贝+删除"，那就是**永久删除**，本程序不干这事。这条红线和 Windows 侧一致——找不到合规回收站就宁可不删。
- **"是谁占着它"**：macOS/Linux 用 `lsof` 查出进程名与 PID。两边都**只查不杀**，绝不替用户结束任何进程。
- **应用窗口**：Windows 保留内嵌 WebView2 的原生窗口；**macOS/Linux 用系统默认浏览器打开界面**。这是**有意的产品决定，不是没做完**：原生窗口要么依赖 WebKitGTK（多数发行版不预装，会毁掉"一个文件拷过去就能跑"），要么得另写 Objective-C 的 WKWebView 宿主。功能一个不少——令牌、Host 白名单、后台删除作业、原生文件夹选择、心跳退出全都在。
- **CI 三平台矩阵**：新增 `.github/workflows/ci.yml`，`ubuntu-latest` 与 `macos-latest` 跑 `make check`，`windows-latest` 装 MinGW-w64 后跑 `tools/run_tests.sh`。原有的 `release.yml` 仍然只出 Windows exe。
- **验收**：新增 `tools/run_tests_posix.sh`，与 Windows 的 `tools/run_tests.sh` **共用同一份判卷基准**（同一个 fixture、同一份 manifest），只把平台相关的断言改写（固定盘 = `/`、回收站按 freedesktop 规范、原生弹窗只做"不崩"的冒烟）；用临时 `XDG_DATA_HOME` 做隔离，不碰用户真回收站。

### 三平台共用一份密码学

AES-256-CBC 与 SHA-256 从"依赖 Windows BCrypt"改成 `src/crypto.c` 里自己实现的一份 C（已用 NIST 标准测试向量验证）。好处很实在：Windows 上那套断言（内嵌资源加解密往返 + exe 里查不到明文）一旦全绿，等于这份实现在 macOS/Linux 上也验过了。

### 修掉的三个真缺陷（P0，都有明确复现路径）

1. **扫描中途关页面 / 刷新会 use-after-free**：退出清理原来不看扫描是否在跑就释放结果集，而扫描线程是 detached、没有停止位、还握着计划指针继续解引用，可能直接崩。现在改成"**置停止位 → 带超时等它收手 → 才释放**"，等不到就放弃这次退出、下一圈再试。
2. **刷新一下服务就永久死掉**：页面靠 `POST /api/bye` 告诉服务端"我关了"，但刷新也会触发 pagehide，服务端分不清——一收到就退出，于是应用窗口还开着、页面永久失联。现在加了 **5 秒告别宽限期**：宽限期内只要再收到一次心跳（`/api/status` 也算心跳），就当作"是刷新"并撤销退出；配套在应用窗口里关掉了 Ctrl+R / F5（`AreBrowserAcceleratorKeysEnabled`）。
3. **监听 socket 永不关闭**：原来服务循环的每一条返回路径都不关监听 socket、也不收网络栈，会出现"窗口活着、服务已死、端口还绑着、backlog 排满但没人 accept"，之后连上去的请求挂到 30 秒超时。现在所有出口都汇到一个收尾函数。

### 变快的地方

- **去重阶段改成并行**（README 自己承认过"比扫描还慢"的一步）：工作池里每个线程自己抢下标、写自己的结果槽，所以**结果数组不需要任何锁**；每个线程自带 64KB 缓冲与哈希状态，不再"每个文件 malloc 一次"。结果确定性与串行版完全一致——并行只改变"谁算的"，不改变"算出来是什么"。
- **测量阶段**（自定义扫描的进度分母）去掉了每条目 2 次 malloc 与一次全路径小写分配，改成可复用缓冲；主扫描的排除前缀匹配也按常见长度走栈缓冲，不再每目录一次 malloc。
- **如实保留一条已知成本**：自定义扫描仍然是"先预测量、再真扫"两遍枚举。为什么留着——进度条的分母要精确，而 `bytes_total` 为 0 时前端只能退化成"按盘计数"、单根自定义扫描的进度条会一直停在 0%。两遍枚举换来的是准确的速度与剩余时间。

### 界面与交互修复

- `.top-alert`（令牌失效 / 旧页面的醒目横幅）原来会把整页压塌成 188px 侧栏——grid 自动排布是稀疏的，光加 `grid-column: 1/-1` 不够，必须同时 `order: -1`。
- 浅色主题对比度提到 WCAG AA 以上：`--ink-3` 3.76:1 → **5.66:1**，`--gold` 3.42:1 → **4.88:1**（暗色侧本来就达标，没动）。
- `@keyframes toast-life` 原来**根本不存在**（引用了一个未定义的动画，所谓的"倒计时条"完全无效）；文件流的 `both` 填充改成 `backwards`（否则"越旧越淡"被动画结束态压掉），并且只在内容真的变化时才重建 DOM（原来每 600ms 重建 9 行，一直在抖）。
- 键盘可达：面包屑、表格行、行内"点开看这个文件夹"全部可聚焦可回车——原来**键盘用户能删文件，却不能下钻**；小格子的焦点环无条件绘制；下钻后焦点交还给新容器。
- 扫描进度对读屏可见：按 10% 台阶节流的 live 区域，不是每 600ms 播报一次。
- 原生 `confirm` / `alert` 全部收敛成行内确认与 toast（项目注释早就论证过：原生对话框被浏览器"阻止更多对话框"勾掉后会静默返回 false，表现为"点了没反应"；删除路径早就改了，扫描路径这次跟上）。
- 报告拉取失败不再停在空屏（有加载态 + 可读原因）；面板切换动画加了重入保护；侧栏 hover 不再触发布局；三个无限循环动画收敛；补 `color-scheme` 与 `::placeholder`（暗色下 placeholder 原来约 2.1:1，完全看不清），并在首帧前落定主题（消白闪）；删掉两处死代码。

### 清理

- `forge.bat clean` 补全：原来只删几种文件，`build/` 下 84MB 的 Edge 用户数据目录与截图全留着。
- 验收脚本的 Edge profile 清理挂到了 EXIT trap：原来只在开头清，每次跑完必留 57MB / 22MB。
- 删除红线断言升级：从"盯 Win32 的 DeleteFileW"改成"盯平台原语 `plat_unlink` / `plat_rmdir`，调用点只许在 `purge.c`"——三平台共用同一条判据。

### 限制（如实写）

- **macOS/Linux 不内嵌应用窗口**，界面用系统默认浏览器打开（原因见上，这是有意的取舍）。功能不缺，但确实没有 Windows 那种"一个自己的窗口"。
- **POSIX 上的反调试闸门比 Windows 浅**：只查进程有没有被 `ptrace` 附着，不查硬件断点、也不扫逆向工具进程名。内嵌资源仍是两层加密（按资源名派生的掩码 + AES-256），静态扒不出明文，但这道门不能当成 Windows 侧的等价防线。
- **自定义扫描仍是两遍枚举**（预测量 + 真扫），见上面"变快的地方"里的取舍说明。
- **macOS/Linux 的可执行文件未做代码签名**：首次运行可能需要在系统设置里放行（macOS 在"隐私与安全性"里点"仍要打开"；Linux 记得 `chmod +x`）。
- 人工逆向仍然能拿到界面代码——本地程序不存在绝对防破解，这套只是把成本从「随手一扒」抬到「得专门写工具」。这条从 v1.4.0 起就没变。

### 内核

单进程纯 C（C99）＋ 手写 HTTP 服务（Windows 走 winsock、POSIX 走 BSD socket，同一份 `webserver.c`，19 个接口）＋ 原生 HTML/CSS/JS 界面（无 Node、无构建工具、无外部 CDN）。

目录树是 arena 数组 + 孩子-兄弟索引；扫描用显式栈分帧推进（每帧 ≤5ms，Windows 用 FindFirstFileExW、POSIX 用 opendir/readdir）；Top-K 用定长小顶堆；去重是三级流水线（大小分桶 → 头尾 4KB 抽样 xxh64 → 全量哈希，现已并行）；快照是自建的 DSNK 二进制格式（魔数 + 定长节点表 + 名字池 + CRC32 尾）。每个结构的原理、优化前后、以及「别的语言一般怎么做」都写在仓库的 `docs/代码精读手册.md` 里。

### 界面源码加固（沿用 v1.4.0，未变）

界面四件套（现在是五件）先 gzip，再按资源名派生的掩码流逐字节打乱，最后 AES-256-CBC；密钥 32 字节按公式打散进一张 256 字节的池子（其余是干扰字节）；每次请求现解、发完立刻擦；被调试就拒绝解密。

### 验收

```
Windows：
bash tools/run_tests.sh     → ALL PASS assertions=183 skipped=0
bash tools/accept_web.sh    → WEB ACCEPT PASS (57)
bash tools/accept_ui.sh     → UI ACCEPT PASS（真点一遍删除）
bash tools/accept_dup.sh    → DUP ACCEPT PASS（整组处理 + 磁盘复核）

macOS / Linux：
make check                  → ALL PASS assertions=… skipped=0（断言数由脚本自己统计）
```

删除只进回收站；物理删除只对绿灯单个文件开放，且只经由 `plat_unlink` / `plat_rmdir` 两个平台原语、调用点只许在 `src/purge.c` 一处——都有断言盯着。
