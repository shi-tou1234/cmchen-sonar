/* appwin.c —— 把界面装进一个真正的应用窗口（不再开浏览器标签页）。
 *
 * 做法：窗口 + WebView2（Windows 自带的 Edge 内核，系统组件，不用装）。
 * 界面本身没变——还是那套 HTML/CSS/JS、那套本机 HTTP 接口、那套令牌与加密资源；
 * 变的是"显示在哪"：以前是浏览器标签页，现在是这个程序自己的窗口（有自己的图标、
 * 标题栏、任务栏项，窗口标题跟着页面标题走）。
 *
 * 几个工程决定：
 *  ① 服务端照旧起在本机回环（页面还是从 127.0.0.1 取），所以接口代码一行没改，
 *    验收脚本也不用动；用户看不到任何浏览器/地址栏。
 *  ② WebView2Loader.dll 不额外发文件：它是数据、编在 exe 里，首次运行释放到
 *    %LOCALAPPDATA%\cmchen-sonar\，仍然单文件分发。
 *  ③ WebView2 不可用时返回失败，由 main 回退到原来的"起服务 + 开浏览器"。
 *  ④ 顺手关掉右键菜单与 F12 开发者工具（和"防扒界面代码"是一路的）；调试时设 DS_DEVTOOLS=1。 */
#define WIN32_LEAN_AND_MEAN 1
#include "appwin.h"
#include "fsutil.h"
#include "webserver.h"
#include "xplat.h"
#include <windows.h>
#include <winreg.h>          /* WIN32_LEAN_AND_MEAN 不带它：读 AppsUseLightTheme 要用 */
#include <shellapi.h>
#include <objbase.h>
#include <tlhelp32.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>
#include "WebView2.h"

/* WM_DPICHANGED 是 Win10 的消息，老 MinGW 头文件可能没带：缺了就地补。
 * 值 0x02E0 是 SDK 定数；用到它的 API（SetWindowPos 等）都是老 API，不依赖头文件版本。 */
#ifndef WM_DPICHANGED
#define WM_DPICHANGED 0x02E0
#endif

typedef HRESULT(STDAPICALLTYPE *FnCreateEnv)(
    PCWSTR, PCWSTR, ICoreWebView2EnvironmentOptions *,
    ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *);

static HWND g_hwnd;

void *app_main_hwnd(void) { return (void *)g_hwnd; }
static ICoreWebView2Controller *g_ctl;
static ICoreWebView2 *g_wv;
static int g_ready;          /* 环境/控制器就绪 */
static int g_failed;
static LONG g_ref = 1;

/* ---------- 退出看门狗 ----------
 * 本机实测（2026-09-28）：部分机器上 WebView2 运行时的收尾会被搅到几十秒甚至几分钟
 * 不返回（crashpad/CrashSender 一族——用户见过的"Error launching CrashSender.exe"弹窗
 * 就是同源环节，多半是杀软搅局）。症状有两个：WM_DESTROY 后消息循环里某个 WebView2
 * 回调阻塞（WM_QUIT 一直排不上）；以及收尾期的失败回调把 g_failed 误置 1。
 * 后果是"窗口明明关了，进程却还挂着"。
 * 看门狗的职责只有一个：WM_DESTROY 之后给 UI 线程一段自然退场的时间，到点还没走完
 * 就硬退。预算动态判（不看 WM_DESTROY 那一瞬间的采样）：先给 5 秒；期间只要见过
 * 作业在跑，就抬到 95 秒（删除最多等 60 秒、服务线程 join 上限 90 秒，都罩得住）——
 * 免得"关窗和删除作业几乎同时发生"时误用短预算、把删除收尾硬杀在半路。
 * 宿主进程一死，browser 进程靠管道断开自己收场。 */
static volatile LONG g_main_done;   /* app_run 走到头（含回退路径）置 1 */

static DWORD WINAPI exit_watchdog(LPVOID param)
{
    (void)param;
    DWORD waited = 0;
    int busy_seen = 0;
    for (;;) {
        if (g_main_done) return 0;
        if (web_job_busy()) busy_seen = 1;
        DWORD budget = busy_seen ? 95000 : 5000;
        if (waited >= budget) break;
        Sleep(200);
        waited += 200;
    }
    if (!g_main_done) TerminateProcess(GetCurrentProcess(), 0);
    return 0;
}

/* ---------- 资源里带着的 WebView2Loader.dll：释放到 %LOCALAPPDATA%\cmchen-sonar ---------- */
#define IDR_WV2LOADER 2

/* 带守卫的宽串拼接：任何一段装不下就整体失败，绝不静默截断/越界 */
static int wcscat_checked(wchar_t *buf, size_t cch, const wchar_t *suffix)
{
    size_t len = wcslen(buf), sl = wcslen(suffix);
    if (len + sl + 1 > cch) return -1;
    memcpy(buf + len, suffix, (sl + 1) * sizeof(wchar_t));
    return 0;
}

/* %LOCALAPPDATA%\cmchen-sonar[+后缀...]：拼接守卫必须按"拼完之后"的总长算。
 * 旧三处调用点各写各的（extract_loader/wipe_app_data_dir/app 主流程）：守卫只查
 * 环境变量本身装不装得下，变量装下了但没给后缀留余量就是 wcscat 越界——
 * LOCALAPPDATA 接近 MAX_PATH 即栈溢出（P0-9，2026-10-05 审查精确定界：三处同款、
 * 两处有洞）。抽成共享 helper：缓冲给 MAX_PATH*2，任何一段装不下整体失败。 */
static int appdata_sonar_dir(wchar_t *buf, size_t cch, const wchar_t *const *suffixes)
{
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", buf, (DWORD)cch);
    if (n == 0 || n >= (DWORD)cch) return -1;   /* 变量缺失或长到装不下 */
    buf[n] = 0;
    for (int i = 0; suffixes[i]; i++)
        if (wcscat_checked(buf, cch, suffixes[i]) != 0) return -1;
    return 0;
}

static int extract_loader(wchar_t *out_path, size_t out_cch)
{
    /* 先看 exe 同目录有没有（开发时直接拷一份更省事），有就直接用 */
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash) {
            slash[1] = L'\0';
            if (wcscat_checked(exe, MAX_PATH, L"WebView2Loader.dll") == 0 &&
                wcslen(exe) < out_cch && GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES) {
                wcscpy(out_path, exe);
                return 0;
            }
        }
    }
    /* 显式转 LPCWSTR：新一点的 GCC 把 MAKEINTRESOURCE 的 LPWSTR 当不兼容（本地 8.1 只警告） */
    HRSRC res = FindResourceW(NULL, (LPCWSTR)MAKEINTRESOURCEW(IDR_WV2LOADER), (LPCWSTR)RT_RCDATA);
    if (!res) return -1;
    DWORD size = SizeofResource(NULL, res);
    HGLOBAL hg = LoadResource(NULL, res);
    const void *data = hg ? LockResource(hg) : NULL;
    if (!data || size == 0) return -1;
    wchar_t dir[MAX_PATH * 2];
    const wchar_t *dsfx[] = { L"\\cmchen-sonar", NULL };
    if (appdata_sonar_dir(dir, MAX_PATH * 2, dsfx) != 0) return -1;   /* 变量缺失/过长：宁可让上层回退，也别拼接越界 */
    CreateDirectoryW(dir, NULL);
    DWORD attrs = GetFileAttributesW(dir);
    if (attrs == INVALID_FILE_ATTRIBUTES || !(attrs & FILE_ATTRIBUTE_DIRECTORY) ||
        (attrs & FILE_ATTRIBUTE_REPARSE_POINT)) return -1;
    wchar_t path[MAX_PATH * 2];
    wcscpy(path, dir);
    if (wcscat_checked(path, MAX_PATH * 2, L"\\WebView2Loader.dll") != 0) return -1;
    /* 已存在且大小一致就不重写（避免每次启动都动文件） */
    WIN32_FILE_ATTRIBUTE_DATA fad;
    if (GetFileAttributesExW(path, GetFileExInfoStandard, &fad) &&
        fad.nFileSizeLow == size) {
        wcsncpy(out_path, path, out_cch - 1);
        out_path[out_cch - 1] = 0;
        return 0;
    }
    HANDLE f = CreateFileW(path, GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return -1;
    DWORD wrote = 0;
    BOOL ok = WriteFile(f, data, size, &wrote, NULL);
    CloseHandle(f);
    if (!ok || wrote != size) return -1;
    wcsncpy(out_path, path, out_cch - 1);
    out_path[out_cch - 1] = 0;
    return 0;
}

/* ---------- WebView2 浏览痕迹自清（启动前执行） ----------
 * 第三方逆向报告核实：内嵌 Chromium 的持久 profile 会把启动 URL（含令牌）写进
 * History/Cookies 一类文件，同机进程读盘即可取走。这里在每次启动前把敏感子项删掉
 * （删不掉就跳过——被占用不致命，下次再试）。调试口模式用独立目录、验收要复现现场，不动它。 */
static void cleanup_wv2_traces(void)
{
    if (getenv("DS_WEBVIEW_DEBUG_PORT")) return;
    wchar_t base[MAX_PATH];
    DWORD n = GetEnvironmentVariableW(L"LOCALAPPDATA", base, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return;
    char base8[2048];
    if (!WideCharToMultiByte(CP_UTF8, 0, base, -1, base8, sizeof base8, NULL, NULL)) return;
    static const char *rel[] = {
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\History",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\History-journal",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Visited Links",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Top Sites",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Top Sites-journal",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Favicons",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Favicons-journal",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Web Data",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Web Data-journal",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Login Data",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Login Data-journal",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Network\\Cookies",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Network\\Cookies-journal",
        "\\cmchen-sonar\\wv2\\EBWebView\\Default\\Network\\Network Persistent State",
        NULL
    };
    int cleaned = 0;
    for (int i = 0; rel[i]; i++) {
        char p[4096];
        if (strlen(base8) + strlen(rel[i]) + 1 >= sizeof p) continue;
        snprintf(p, sizeof p, "%s%s", base8, rel[i]);
        if (xremove_quiet(p)) cleaned++;
    }
    if (cleaned) printf("APP_WV2_CLEAN %d\n", cleaned);
}

/* ---------- 自管目录整体自清（0 残留） ----------
 * 历史：这里原先只有上面的 cleanup_wv2_traces()——每次启动前删掉 profile 里的敏感
 * 子项，但**目录本身和增量产物一律不管**。实测（2026-09-29）那套口径的直接后果：
 * 调试口模式每次运行留下的 wv2-dbg-<pid> 从没人收，累积 83 个目录 / 1.45 GB；
 * 另外 v2.2.0 删掉的「与上次比」功能还在盘上留了个孤儿 snap/ 目录。
 * 而且"下次启动前才抹掉"意味着**本次退出到下次启动之间，令牌一直躺在
 * Chromium 的 History/Visited Links 里**——同机进程读盘就能取走。
 *
 * 所以改成：默认把整棵 %LOCALAPPDATA%\cmchen-sonar 清掉。
 * 时机选在**启动前**：此刻 WebView2Loader.dll 也还没被 LoadLibrary，退出路径另有一
 * 次尽力而为的全清（但那时 DLL 正被自己加载着、浏览器子进程也未必收完）。
 * "上一轮的 msedgewebview2 早已退出"只在正常退出时成立——硬杀之后不成立，
 * 所以启动调用点走 wipe_app_data_dir_retry()（下面），别直接调这个。
 *
 * DS_KEEP_TRACES=1 保留整棵目录（调试/验收复盘现场）——此时退回细粒度痕迹清理。
 * 返回 0 = 已无残留，1 = 仍有残留（被占用等；下次启动会再试）。 */
static int wipe_app_data_dir(void)
{
    wchar_t dir[MAX_PATH * 2];
    const wchar_t *wsfx[] = { L"\\cmchen-sonar", NULL };
    if (appdata_sonar_dir(dir, MAX_PATH * 2, wsfx) != 0) return 1;
    char dir8[2048];
    if (!WideCharToMultiByte(CP_UTF8, 0, dir, -1, dir8, sizeof dir8, NULL, NULL)) return 1;
    return xwipe_tree(dir8) ? 0 : 1;
}

/* 启动前的清扫值得比退出时多等一会儿。
 *
 * 上面那句"此刻上一轮的 msedgewebview2 早已退出"对正常退出成立，对硬杀/崩溃不成立：
 * 父进程被 taskkill /F 带走后，浏览器子进程不会跟着死——它们盯着管道自己收场，在那之前
 * 还攥着 profile 里的文件句柄。而 xwipe_tree 不重试（见 xplat_win.c：单文件删除失败
 * 就整棵记失败），于是整棵树删不掉、报 1。可这恰恰是令牌最不该留下的时刻：上一轮崩了，
 * 用户可能几天不重启程序，那一枚令牌就一直在 Chromium 的 History/Visited Links 里躺着，
 * 同机任何进程读盘就能取走——"下次启动会再试"在这个场景下等于没有。
 *
 * 所以启动路径做有界重试 100/300/900ms（合计约 1.3s）：孤儿进程通常在这之内退出，
 * 于是绝大多数崩溃残留在**本次**启动就被清掉。仍不为 0 就照实报 1，交给下一次启动。
 * 常态（没有残留）xwipe_tree 立刻返回，不进重试循环，启动延迟不受影响。
 *
 * 退出路径（exit_scrub）刻意不做这个等待：那会儿程序正在退出，让用户对着窗口多等一秒
 * 换一层残留不划算；退出时还另有 reap_own_browsers() 先收自己的子进程，命中率本来就高。 */
static int wipe_app_data_dir_retry(void)
{
    static const DWORD waits[] = { 100, 300, 900 };
    int r = wipe_app_data_dir();
    for (unsigned i = 0; r && i < sizeof waits / sizeof waits[0]; i++) {
        Sleep(waits[i]);
        r = wipe_app_data_dir();
        if (!r) printf("APP_SWEEP_RETRY %u ok\n", (unsigned)(i + 1));
    }
    return r;
}

/* 叫停"本进程自己拉起来的" WebView2 浏览器子进程（msedgewebview2.exe）。
 * 退出全清要动 profile 目录，而浏览器子进程可能还攥着里面几十个文件；宿主一死它们
 * 本来也会自己收场（盯着管道），这里只是别把"0 残留"赌在那几百毫秒上。
 * 只按父进程 PID 认亲：别的程序拉起的 WebView2 一概不碰。 */
static void reap_own_browsers(void)
{
    DWORD me = GetCurrentProcessId();
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    int killed = 0;
    if (Process32FirstW(snap, &pe)) {
        do {
            if (pe.th32ParentProcessID != me) continue;
            if (_wcsicmp(pe.szExeFile, L"msedgewebview2.exe") != 0) continue;
            HANDLE ph = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pe.th32ProcessID);
            if (!ph) continue;
            if (TerminateProcess(ph, 0)) { WaitForSingleObject(ph, 3000); killed++; }
            CloseHandle(ph);
        } while (Process32NextW(snap, &pe));
    }
    CloseHandle(snap);
    if (killed) printf("APP_REAP_BROWSERS %d\n", killed);
}

/* 退出前的全清。ld 是 WebView2Loader.dll 的模块句柄（本进程加载着它，
 * 不先 FreeLibrary 就删不掉——已加载的镜像段是锁着的）。
 * 打印 APP_RESIDUE <n>：0 = 盘上已无残留，这是验收断言点；
 * DS_KEEP_TRACES=1 时打 APP_RESIDUE keep（有意保留现场，不算失败）。 */
static void exit_scrub(HMODULE *ld)
{
    if (getenv("DS_KEEP_TRACES")) {
        printf("APP_RESIDUE keep\n");
        fflush(stdout);
        return;
    }
    if (ld && *ld) { FreeLibrary(*ld); *ld = NULL; }
    reap_own_browsers();
    printf("APP_RESIDUE %d\n", wipe_app_data_dir());
    fflush(stdout);
}

/* ---------- 界面底色：窗口/WebView2 表面的兜底色，跟页面底色一致 ----------
 * WebView2 的合成表面默认是**纯白**：首帧没铺满客户区时（时序、缩放、跨屏都有可能），
 * 用户看到的就是窗边一条白的缝——v2.0.x 用"定时器做三次 1px 推-回逼全量重绘"去赌它，
 * 赌输的机器（换了块屏、首帧来得慢）白条就复发。根治是把兜底色本身换成页面底色：
 *   ① 控制器默认底色（ICoreWebView2Controller2::put_DefaultBackgroundColor）——
 *     这是 Electron 系应用"窗口背景色=页面背景色"约定在 WebView2 里的对应物；
 *   ② 窗口类背景刷——webview 就绪前那零点几秒用的也是同一款。
 * 缝还在，但颜色和页面一样，肉眼不可见，白条从"白色"变成"看不见"。
 * 跟哪一款？页面 prefers-color-scheme 默认跟随系统"应用模式"（style.css :root 的
 * --bg-0 暖纸 / --dark-bg-0 暖黑），这里读同一个设置；读不到按亮色兜底。
 * 注意 app.js 里用户手动切的主题存 localStorage，C 侧无从得知——那种组合下首帧
 * 可能闪一下另一款的底色，比闪白/白条好一个量级。 */
static COLORREF theme_base_rgb(void)
{
    DWORD light = 1, size = sizeof light;
    HKEY k;
    if (RegOpenKeyExW(HKEY_CURRENT_USER,
                      L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                      0, KEY_READ, &k) == ERROR_SUCCESS) {
        if (RegQueryValueExW(k, L"AppsUseLightTheme", NULL, NULL, (LPBYTE)&light, &size) != ERROR_SUCCESS)
            light = 1;
        RegCloseKey(k);
    }
    return light ? RGB(0xF4, 0xEB, 0xD4) : RGB(0x17, 0x12, 0x08);
}

/* ---------- 回调对象 ---------- */
static HRESULT STDMETHODCALLTYPE ctl_qi(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t, REFIID r, void **p);
static ULONG STDMETHODCALLTYPE ctl_addref(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t);
static ULONG STDMETHODCALLTYPE ctl_release(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t);
static HRESULT STDMETHODCALLTYPE title_qi(ICoreWebView2DocumentTitleChangedEventHandler *t, REFIID r, void **p);
static ULONG STDMETHODCALLTYPE title_addref(ICoreWebView2DocumentTitleChangedEventHandler *t);
static ULONG STDMETHODCALLTYPE title_release(ICoreWebView2DocumentTitleChangedEventHandler *t);

static HRESULT STDMETHODCALLTYPE env_qi(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *t, REFIID r, void **p)
{
    *p = NULL;
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler)) { *p = t; return S_OK; }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE env_addref(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *t)
{ (void)t; return (ULONG)InterlockedIncrement(&g_ref); }
static ULONG STDMETHODCALLTYPE env_release(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *t)
{ (void)t; return (ULONG)InterlockedDecrement(&g_ref); }
static HRESULT STDMETHODCALLTYPE ctl_invoke(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t,
                                            HRESULT hr, ICoreWebView2Controller *ctl);

static char g_url[512];   /* 服务端就绪后填进来的完整地址 */

static HRESULT STDMETHODCALLTYPE env_invoke(ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler *t,
                                            HRESULT hr, ICoreWebView2Environment *env)
{
    (void)t;
    if (FAILED(hr) || !env) { g_failed = 1; PostMessageW(g_hwnd, WM_CLOSE, 0, 0); return S_OK; }
    env->lpVtbl->AddRef(env);
    static ICoreWebView2CreateCoreWebView2ControllerCompletedHandlerVtbl cvt = {
        ctl_qi, ctl_addref, ctl_release, ctl_invoke };
    static ICoreWebView2CreateCoreWebView2ControllerCompletedHandler ch;
    ch.lpVtbl = &cvt;
    g_ctl = NULL;
    if (FAILED(env->lpVtbl->CreateCoreWebView2Controller(env, g_hwnd, &ch))) {
        g_failed = 1;
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
    }
    return S_OK;
}
static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandlerVtbl g_envvt = {
    env_qi, env_addref, env_release, env_invoke };

static HRESULT STDMETHODCALLTYPE ctl_qi(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t, REFIID r, void **p)
{
    *p = NULL;
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_ICoreWebView2CreateCoreWebView2ControllerCompletedHandler)) { *p = t; return S_OK; }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE ctl_addref(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t)
{ (void)t; return (ULONG)InterlockedIncrement(&g_ref); }
static ULONG STDMETHODCALLTYPE ctl_release(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t)
{ (void)t; return (ULONG)InterlockedDecrement(&g_ref); }
static HRESULT STDMETHODCALLTYPE title_invoke(ICoreWebView2DocumentTitleChangedEventHandler *t, ICoreWebView2 *s, IUnknown *a);
static ICoreWebView2NewWindowRequestedEventHandlerVtbl g_nwvt;   /* 定义在下方 */

static HRESULT STDMETHODCALLTYPE ctl_invoke(ICoreWebView2CreateCoreWebView2ControllerCompletedHandler *t,
                                            HRESULT hr, ICoreWebView2Controller *ctl)
{
    (void)t;
    if (FAILED(hr) || !ctl) { g_failed = 1; PostMessageW(g_hwnd, WM_CLOSE, 0, 0); return S_OK; }
    g_ctl = ctl;
    g_ctl->lpVtbl->AddRef(g_ctl);
    RECT rc;
    GetClientRect(g_hwnd, &rc);
    g_ctl->lpVtbl->put_Bounds(g_ctl, rc);
    g_ctl->lpVtbl->put_IsVisible(g_ctl, TRUE);
    /* 白条根治（见 theme_base_rgb）：控制器默认底色换成页面底色。
     * 老的"定时器 1px 推-回"保留在下面当第二道保险，但它只是逼重绘——
     * 这里才是让"没画到的缝"不可见的那一刀。 */
    {
        ICoreWebView2Controller2 *c2 = NULL;
        if (SUCCEEDED(g_ctl->lpVtbl->QueryInterface(g_ctl, &IID_ICoreWebView2Controller2, (void **)&c2)) && c2) {
            COLORREF base = theme_base_rgb();
            COREWEBVIEW2_COLOR col;
            col.A = 0xFF;
            col.R = GetRValue(base);
            col.G = GetGValue(base);
            col.B = GetBValue(base);
            c2->lpVtbl->put_DefaultBackgroundColor(c2, col);
            c2->lpVtbl->Release(c2);
        }
    }
    if (FAILED(g_ctl->lpVtbl->get_CoreWebView2(g_ctl, &g_wv)) || !g_wv) {
        g_failed = 1;
        PostMessageW(g_hwnd, WM_CLOSE, 0, 0);
        return S_OK;
    }
    /* 界面代码保护：默认关掉右键菜单与开发者工具；DS_DEVTOOLS=1 时保留（调试用） */
    const char *dev = getenv("DS_DEVTOOLS");
    int keep_tools = (dev && dev[0] == '1');
    ICoreWebView2Settings *st = NULL;
    if (SUCCEEDED(g_wv->lpVtbl->get_Settings(g_wv, &st)) && st) {
        st->lpVtbl->put_AreDefaultContextMenusEnabled(st, keep_tools ? TRUE : FALSE);
        st->lpVtbl->put_AreDevToolsEnabled(st, keep_tools ? TRUE : FALSE);
        st->lpVtbl->put_IsStatusBarEnabled(st, FALSE);
        st->lpVtbl->put_AreDefaultScriptDialogsEnabled(st, TRUE);  /* 页面里有 alert/confirm 兜底 */
        st->lpVtbl->Release(st);
    }
    static ICoreWebView2DocumentTitleChangedEventHandlerVtbl tvt = {
        title_qi, title_addref, title_release, title_invoke };
    static ICoreWebView2DocumentTitleChangedEventHandler th;
    th.lpVtbl = &tvt;
    EventRegistrationToken tok;
    g_wv->lpVtbl->add_DocumentTitleChanged(g_wv, &th, &tok);
    /* 页面里点外链不该开出新窗口：这程序没有"浏览网页"这回事 */
    static ICoreWebView2NewWindowRequestedEventHandler nwh;
    nwh.lpVtbl = &g_nwvt;
    EventRegistrationToken tok2;
    g_wv->lpVtbl->add_NewWindowRequested(g_wv, &nwh, &tok2);
    if (g_url[0]) {
        wchar_t wurl[600];
        MultiByteToWideChar(CP_UTF8, 0, g_url, -1, wurl, 600);
        g_wv->lpVtbl->Navigate(g_wv, wurl);
        /* URL 里带着启动令牌：交给 WebView2 之后，本进程立刻擦掉自己的副本——
         * 服务端那份（g_endpoint/g_token_raw）也一并请掉；校验只认哈希，不受影响。 */
        xsecure_zero(wurl, sizeof wurl);
        xsecure_zero(g_url, sizeof g_url);
        web_clear_launch_secrets();
    }
    g_ready = 1;
    /* 启动重绘保险：少数机器上 WebView2 首帧表面的最右侧会留一条未重绘的缝
     * （用户实测：窗口右边出现一条白边，手动拖一下窗口就没了——拖动会触发全量重绘）。
     * 这里起一个定时器替用户做三次 1px 的"推-回"，成本是三次空 resize。 */
    SetTimer(g_hwnd, 1, 400, NULL);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE title_qi(ICoreWebView2DocumentTitleChangedEventHandler *t, REFIID r, void **p)
{
    *p = NULL;
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_ICoreWebView2DocumentTitleChangedEventHandler)) { *p = t; return S_OK; }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE title_addref(ICoreWebView2DocumentTitleChangedEventHandler *t)
{ (void)t; return (ULONG)InterlockedIncrement(&g_ref); }
static ULONG STDMETHODCALLTYPE title_release(ICoreWebView2DocumentTitleChangedEventHandler *t)
{ (void)t; return (ULONG)InterlockedDecrement(&g_ref); }
static HRESULT STDMETHODCALLTYPE title_invoke(ICoreWebView2DocumentTitleChangedEventHandler *t, ICoreWebView2 *s, IUnknown *a)
{
    (void)t; (void)a;
    LPWSTR title = NULL;
    if (SUCCEEDED(s->lpVtbl->get_DocumentTitle(s, &title)) && title && title[0]) {
        SetWindowTextW(g_hwnd, title);   /* 窗口标题跟着页面走：外部可据此判断"页面真的跑起来了" */
        CoTaskMemFree(title);
    }
    return S_OK;
}

/* 页面里点外链不能开出新窗口（这程序没有"浏览网页"这回事） */
static HRESULT STDMETHODCALLTYPE nw_qi(ICoreWebView2NewWindowRequestedEventHandler *t, REFIID r, void **p);
static ULONG STDMETHODCALLTYPE nw_addref(ICoreWebView2NewWindowRequestedEventHandler *t);
static ULONG STDMETHODCALLTYPE nw_release(ICoreWebView2NewWindowRequestedEventHandler *t);
static HRESULT STDMETHODCALLTYPE nw_invoke(ICoreWebView2NewWindowRequestedEventHandler *t,
                                           ICoreWebView2 *s, ICoreWebView2NewWindowRequestedEventArgs *a)
{
    (void)t; (void)s;
    a->lpVtbl->put_Handled(a, TRUE);
    return S_OK;
}
static ICoreWebView2NewWindowRequestedEventHandlerVtbl g_nwvt = { nw_qi, nw_addref, nw_release, nw_invoke };
static HRESULT STDMETHODCALLTYPE nw_qi(ICoreWebView2NewWindowRequestedEventHandler *t, REFIID r, void **p)
{
    *p = NULL;
    if (IsEqualIID(r, &IID_IUnknown) || IsEqualIID(r, &IID_ICoreWebView2NewWindowRequestedEventHandler)) { *p = t; return S_OK; }
    return E_NOINTERFACE;
}
static ULONG STDMETHODCALLTYPE nw_addref(ICoreWebView2NewWindowRequestedEventHandler *t)
{ (void)t; return (ULONG)InterlockedIncrement(&g_ref); }
static ULONG STDMETHODCALLTYPE nw_release(ICoreWebView2NewWindowRequestedEventHandler *t)
{ (void)t; return (ULONG)InterlockedDecrement(&g_ref); }

/* ---------- 窗口 ---------- */

/* 问某块屏**当前**生效的 DPI。逐级退回、全部动态取，老系统不拖累启动也不至于算崩：
 *   ① GetDpiForMonitor（shcore, Win8.1+）——主路径。特意不用 GetDpiForSystem：
 *      那个拿的是"登录那一刻"的系统 DPI，用户登录后把缩放从 100% 拖到 150% 不注销
 *      就还是旧值，换算会失效；GetDpiForMonitor 返回这块屏**当前**值；
 *   ② GetDpiForSystem（Win10 1607+）——shcore 都没有的老机器；
 *   ③ GetDeviceCaps——最后兜底，都不行按 96（=不缩放，行为同修复前）。 */
static int dpi_for_monitor(HMONITOR mon)
{
    typedef HRESULT (WINAPI *PfnGdm)(HMONITOR, int, UINT *, UINT *);
    typedef UINT (WINAPI *PfnGfs)(void);
    if (mon) {
        HMODULE sc = LoadLibraryW(L"shcore.dll");
        if (sc) {
            PfnGdm pg = (PfnGdm)(void *)GetProcAddress(sc, "GetDpiForMonitor");
            if (pg) {
                UINT dx = 0, dy = 0;
                if (SUCCEEDED(pg(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
                    FreeLibrary(sc);
                    return (int)dx;
                }
            }
            FreeLibrary(sc);
        }
    }
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u) {
        PfnGfs pfs = (PfnGfs)(void *)GetProcAddress(u, "GetDpiForSystem");
        if (pfs) { UINT d = pfs(); if (d > 0) return (int)d; }
    }
    HDC dc = GetDC(NULL);
    int d = 0;
    if (dc) { d = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(NULL, dc); }
    return d > 0 ? d : 96;
}

/* 窗口尺寸换算用的 DPI：有窗口问窗口（跟随它所在屏），没窗口问主屏当前生效值。
 * GetDpiForWindow（Win10 1703+）最准，问的就是这个窗口所在的屏；没有窗口（建窗前）
 * 才退到 dpi_for_monitor 的主屏链。 */
static int dpi_now(HWND h)
{
    typedef UINT (WINAPI *PfnGfw)(HWND);
    if (h) {
        HMODULE u = GetModuleHandleW(L"user32.dll");
        if (u) {
            PfnGfw pfw = (PfnGfw)(void *)GetProcAddress(u, "GetDpiForWindow");
            if (pfw) { UINT d = pfw(h); if (d > 0) return (int)d; }
        }
    }
    POINT pt = { 0, 0 };
    return dpi_for_monitor(MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY));
}

/* 某个窗口所在屏的工作区（任务栏之内的可用区域）。
 * SystemParametersInfo(SPI_GETWORKAREA) 只答主屏——双屏机器上窗口在副屏时，
 * 拿主屏工作区去钳最小尺寸就会算错，这里按窗口实际所在的屏来。 */
static int work_area_of(HWND h, RECT *out)
{
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return 0;
    *out = mi.rcWork;
    return 1;
}

/* 已经有了就把旧窗口拎到前面，别开第二个（重复双击不该开出一堆窗口）。
 * 类名谁都能注册：只认同名可执行文件的窗口，别被冒名窗口骗走焦点/误判"已运行"。 */
static int same_image_process(DWORD pid)
{
    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!h) return 0;
    wchar_t img[MAX_PATH];
    DWORD n = MAX_PATH;
    int ok = QueryFullProcessImageNameW(h, 0, img, &n) && n > 0;
    CloseHandle(h);
    if (!ok) return 0;
    const wchar_t *base = wcsrchr(img, L'\\');
    base = base ? base + 1 : img;
    return _wcsicmp(base, L"cmchen-sonar.exe") == 0;
}
static HWND find_existing(void)
{
    static const wchar_t *cls = L"SonarApp";
    HWND h = FindWindowW(cls, NULL);
    if (!h) return NULL;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (!pid || !same_image_process(pid)) return NULL;
    return h;
}

static LRESULT CALLBACK WndProc(HWND h, UINT m, WPARAM w, LPARAM l)
{
    switch (m) {
        case WM_SIZE:
            if (g_ctl) {
                RECT rc;
                GetClientRect(h, &rc);
                g_ctl->lpVtbl->put_Bounds(g_ctl, rc);
            }
            return 0;
        case WM_GETMINMAXINFO: {
            MINMAXINFO *mm = (MINMAXINFO *)l;
            /* 最小尺寸 900×620 同样是 96DPI 设计值，按 DPI 等比放大——
             * 不放大的话 150% 机器上最小窗口只剩 ≈600 CSS px，比默认窗口还容易跌破 920 断点。
             * 工作区取窗口**所在屏**的（work_area_of；SPI_GETWORKAREA 只答主屏），
             * 再钳进去：屏幕比最小值还小时（1024×768 @125% 就会）不许把窗口顶出屏幕。 */
            int d = dpi_now(h);
            int minw = MulDiv(900, d, 96), minh = MulDiv(620, d, 96);
            RECT wa;
            if (work_area_of(h, &wa)) {
                if (minw > wa.right - wa.left) minw = wa.right - wa.left;
                if (minh > wa.bottom - wa.top) minh = wa.bottom - wa.top;
            }
            mm->ptMinTrackSize.x = minw;
            mm->ptMinTrackSize.y = minh;
            return 0;
        }
        case WM_DPICHANGED: {
            /* 拖到缩放不同的另一块屏（或在某块屏上改了缩放）：系统按新 DPI 给了
             * 建议矩形，照它重摆窗口；然后立刻把 WebView2 边界贴回**新**客户区——
             * 不贴的话 webview 还按旧屏的物理像素摆着，接缝就是一条没画到的边。
             * （这是"白条换个屏就复发"的另一半根源：WM_SIZE 只管窗口本身变大小，
             * 管不了"窗口没变、屏幕的 DPI 变了"。） */
            RECT *sug = (RECT *)l;
            SetWindowPos(h, NULL, sug->left, sug->top,
                         sug->right - sug->left, sug->bottom - sug->top,
                         SWP_NOZORDER | SWP_NOACTIVATE);
            if (g_ctl) {
                RECT rc;
                GetClientRect(h, &rc);
                g_ctl->lpVtbl->put_Bounds(g_ctl, rc);
            }
            return 0;
        }
        case WM_TIMER:
            if (w == 1 && g_ctl) {
                /* 启动重绘保险（见 ctl_invoke）：1px 推-回 = 一次全量重绘，
                 * 连做三次覆盖"首帧稍后才到"的时序，然后自己停掉。 */
                static int nudge = 0;
                RECT rc, r2;
                GetClientRect(h, &rc);
                r2 = rc;
                r2.right += 1;
                g_ctl->lpVtbl->put_Bounds(g_ctl, r2);
                g_ctl->lpVtbl->put_Bounds(g_ctl, rc);
                if (++nudge >= 3) KillTimer(h, 1);
                return 0;
            }
            break;
        case WM_CLOSE:
            /* 有删除/选目录作业在跑：现在退出会打断回收站搬移（留下"删一半"的目录），
             * 永久删除更是不可逆——这句话必须在关窗前问清楚，而不是事后才发现。 */
            if (web_job_busy()) {
                int r = MessageBoxW(h,
                    L"删除任务还在进行。\n\n现在退出会打断它——文件可能只移了一部分进回收站"
                    L"（永久删除的则无法恢复）。\n\n仍要退出吗？",
                    L"cmchen Sonar", MB_YESNO | MB_ICONWARNING | MB_DEFBUTTON2);
                if (r != IDYES) return 0;   /* 留在原地，作业继续跑 */
            }
            DestroyWindow(h);
            return 0;
        case WM_DESTROY:
            /* 停机三件套的第一步（不阻塞）：扫描立刻收手、删除线程继续跑完、
             * 服务循环走 cleanup（先 join 线程再释放结果——没有"边释放边跑"的竞态）。 */
            web_shutdown_begin();
            /* 关键：**不在 UI 线程上碰 WebView2 的任何收尾调用**。实测（2026-09-28，本机）：
             * Controller::Close() 会被拖到几十秒到几分钟；连最后一步 Release()（引用归零
             * 触发析构）都可能同样卡——WebView2 运行时收尾（crashpad/CrashSender 一族，
             * 正是用户见过的那个弹窗的同源环节）在部分机器上被杀软搅和就会挂住。
             * 所以这里**故意泄漏**这两个 COM 引用、立刻 PostQuitMessage；进程退出时 OS
             * 回收本进程的一切，browser 进程盯着宿主的管道、宿主一死它自己收场。
             * 万一消息循环还是被某个收尾期的 WebView2 回调卡住，上面的退出看门狗
             * 会兜底硬退——窗口关了进程必须在几秒内消失。 */
            g_ctl = NULL;
            g_wv = NULL;
            static int g_wd_started;
            if (!g_wd_started) {
                g_wd_started = 1;
                HANDLE wd = CreateThread(NULL, 0, exit_watchdog, NULL, 0, NULL);
                if (wd) CloseHandle(wd);   /* 分离：看门狗自己看表 */
            }
            PostQuitMessage(0);
            return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

static void enable_dpi_awareness(void)
{
    /* 动态取：老系统没有这个 API 就跳过（不拖累启动） */
    typedef BOOL (WINAPI *PfnCtx)(void *);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (!u) return;
    PfnCtx f = (PfnCtx)(void *)GetProcAddress(u, "SetProcessDpiAwarenessContext");
    if (f) f((void *)-4);            /* DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2 */
}

int app_run(void)
{
    SetConsoleOutputCP(65001);
    /* 崩溃弹窗压制（第一层）：错误模式会被子进程**继承**——msedgewebview2 全家都是
     * 本进程的子进程，SEM_NOGPFAULTERRORBOX 让"xxx has stopped working"这类 WER
     * 故障框在整棵进程树上都不再弹（第二层"关崩溃上报"在下面
     * WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS 处）。错误模式只管"弹不弹框"，
     * 不吞异常也不改退出码：该崩还是崩，只是不再拿一个要用户点确定的框打断人。 */
    SetErrorMode(SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
    /* 服务端照旧只绑回环；关掉"自动开浏览器"——界面进我们自己的窗口 */
    _putenv("DS_NO_OPEN=1");

    HWND prev = find_existing();
    if (prev) {
        ShowWindow(prev, SW_RESTORE);
        SetForegroundWindow(prev);
        printf("APP_ALREADY_RUNNING\n");
        fflush(stdout);
        return 0;
    }

    /* 启动前把自管目录清掉（默认整棵清，理由见 wipe_app_data_dir 注释）。
     * 放在"确认本实例要起自己的窗口"之后：第二个实例不该去动正在运行的那个的痕迹库。
     * DS_KEEP_TRACES=1 只做细粒度痕迹清理，保留整棵目录供复盘。 */
    if (getenv("DS_KEEP_TRACES")) {
        cleanup_wv2_traces();
    } else {
        printf("APP_SWEEP %d\n", wipe_app_data_dir_retry());
        fflush(stdout);
    }

    wchar_t loader[MAX_PATH * 2];
    if (extract_loader(loader, MAX_PATH * 2) != 0) {
        printf("APP_FALLBACK no WebView2Loader\n");
        return 1;
    }
    HMODULE ld = LoadLibraryW(loader);
    if (!ld) { printf("APP_FALLBACK load loader failed\n"); return 1; }
    FnCreateEnv create_env = (FnCreateEnv)(void *)GetProcAddress(ld, "CreateCoreWebView2EnvironmentWithOptions");
    if (!create_env) { printf("APP_FALLBACK no entry point\n"); return 1; }

    /* 先起服务：拿到真实端口再让窗口去加载（服务跑在别的线程上，UI 线程留着跑消息循环） */
    /* DS_APP_ROOT：应用启动后自动扫这个目录（验收脚本用；平时不设就是空着手等用户操作） */
    const char *approot = getenv("DS_APP_ROOT");
    if (web_serve_background(0, (approot && approot[0]) ? approot : NULL, g_url, sizeof g_url, 8000) != 0) {
        /* 就绪超时也要把已起的服务线程叫停并 join，绝不放它跟回退路径的第二个
         * web_serve 共用同一批全局态（两个事件循环同抢一把锁）。 */
        printf("APP_FALLBACK server not ready\n");
        web_shutdown_begin();
        web_shutdown_join(5000);
        return 1;
    }
    {
        /* 日志里只印到端口，不带 ?t=（令牌不再进 stdout/管道/回滚缓冲） */
        char shown[160];
        snprintf(shown, sizeof shown, "%s", g_url);
        char *q = strchr(shown, '?');
        if (q) *q = 0;
        printf("APP_SERVE %s\n", shown);
        fflush(stdout);
    }

    enable_dpi_awareness();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"SonarApp";
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(theme_base_rgb());   /* 底色跟页面走（亮纸/暗黑，见 theme_base_rgb）：窗口任何未画满的缝都不闪白 */
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    /* 打开在哪块屏：跟光标走，不再死盯主屏。
     * 双屏缩放不同的机器上，"人在这块屏"窗口却总开在另一块，而且换算用的是主屏
     * DPI——落到当前屏就错一档，这是"白条/排版错乱换个屏就复发"的另一半根源。
     * 取光标所在屏（探测不到退主屏）的**当前** DPI 与工作区：设计尺寸 1240×860
     * 等比换算、钳到这块屏的任务栏之内再居中。 */
    POINT cpt = { 0, 0 };
    GetCursorPos(&cpt);
    HMONITOR hmon = MonitorFromPoint(cpt, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi;
    memset(&mi, 0, sizeof mi);
    mi.cbSize = sizeof mi;
    int have_wa = GetMonitorInfoW(hmon, &mi);
    RECT wa;
    if (have_wa) wa = mi.rcWork;
    int d = dpi_for_monitor(hmon);
    int w = MulDiv(1240, d, 96), h = MulDiv(860, d, 96);
    if (have_wa) {
        int ww = wa.right - wa.left, wh = wa.bottom - wa.top;
        if (w > ww) w = ww;
        if (h > wh) h = wh;
        int x = wa.left + (ww - w) / 2;
        int y = wa.top + (wh - h) / 2;
        g_hwnd = CreateWindowExW(0, L"SonarApp", L"cmchen Sonar", WS_OVERLAPPEDWINDOW,
                                 x, y, w, h, NULL, NULL, wc.hInstance, NULL);
    } else {
        g_hwnd = CreateWindowExW(0, L"SonarApp", L"cmchen Sonar", WS_OVERLAPPEDWINDOW,
                                 CW_USEDEFAULT, CW_USEDEFAULT, w, h,
                                 NULL, NULL, wc.hInstance, NULL);
    }
    if (!g_hwnd) { printf("APP_FALLBACK create window failed\n"); return 1; }
    /* 打开即最大化铺满整屏（成熟应用的默认观感）：内容铺满客户区，不再有"框旁边
     * 总剩一条没用的地"。还原/拖小之后内容跟着窗口走——WM_SIZE→put_Bounds 管
     * 窗口自身变大小，WM_DPICHANGED 管跨屏，前端 920/760 两档响应式断点管排版；
     * 上面换算好的尺寸是"还原"那一档的落点，不白算。 */
    ShowWindow(g_hwnd, SW_SHOWMAXIMIZED);
    UpdateWindow(g_hwnd);
    /* 黑窗藏起来：这是个应用窗口，不该同时杵着一个控制台。调试时设 DS_CONSOLE=1 留着 */
    const char *keepc = getenv("DS_CONSOLE");
    if (!(keepc && keepc[0] == '1')) {
        HWND con = GetConsoleWindow();
        if (con) ShowWindow(con, SW_HIDE);
    }

    /* 用户数据目录放 LOCALAPPDATA（正常应用该有的位置），不在程序目录留东西。
     * 拼接守卫按"拼完之后"的总长算（P0-9）：缓冲 MAX_PATH*2，装不下走 APP_FALLBACK。 */
    wchar_t udf[MAX_PATH * 2];
    const wchar_t *usfx[] = { L"\\cmchen-sonar", NULL };
    if (appdata_sonar_dir(udf, MAX_PATH * 2, usfx) != 0) {
        printf("APP_FALLBACK no LOCALAPPDATA\n");
        return 1;
    }
    CreateDirectoryW(udf, NULL);   /* 父目录先建（开发态没走过 loader 释放路径时它可能不存在） */
    if (getenv("DS_WEBVIEW_DEBUG_PORT")) {
        /* 调试口模式（验收脚本在用）：每次用独立的用户数据目录 + PID 后缀。
         * WebView2 对"同一 udf 下已有存活浏览器进程"会复用旧进程，而
         * --remote-debugging-port 只在浏览器进程**首次**拉起时生效——上一个测试
         * 残留的 msedgewebview2 会把调试口吃掉（CI 实测：连 127.0.0.1:9444 全程超时）。
         * PID 保证每次都是全新浏览器进程、参数必然生效。 */
        char pid[40];
        snprintf(pid, sizeof pid, "\\wv2-dbg-%lu", (unsigned long)GetCurrentProcessId());
        wchar_t *wpid = fs_utf8_to_utf16(pid, -1);
        int rc = wpid ? wcscat_checked(udf, MAX_PATH * 2, wpid) : -1;
        free(wpid);
        if (rc != 0) { printf("APP_FALLBACK no LOCALAPPDATA\n"); return 1; }
    } else {
        if (wcscat_checked(udf, MAX_PATH * 2, L"\\wv2") != 0) {
            printf("APP_FALLBACK no LOCALAPPDATA\n");
            return 1;
        }
    }
    CreateDirectoryW(udf, NULL);

    static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler eh;
    eh.lpVtbl = &g_envvt;
    /* 浏览器参数走官方支持的环境变量：自造 ICoreWebView2EnvironmentOptions 对象行不通——
     * 运行时来 QI 的是 Options7 那一代接口，自造的对象答不上来，环境直接建不出来（实测踩过）。
     * 这里固定带上"关崩溃上报"两个 Chromium 开关：部分机器上 WebView2 的崩溃上报器
     * （Crashpad → CrashSender.exe）会被杀软拦下或自身启动失败，隔三差五弹
     * 「msedgewebview2 has stopped working / Error launching CrashSender.exe」——
     * 本程序不需要崩溃上报，让它别起来，弹窗的源头就没了（没被运行时认领也无害：
     * 不认识的开关会被浏览器进程静默忽略）。调试口参数（若在）合并进同一个变量。 */
    {
        char args[192];
        const char *dbgport = getenv("DS_WEBVIEW_DEBUG_PORT");
        if (dbgport && dbgport[0]) {
            /* 只接受十进制端口：这个值会拼进 Chromium 命令行；不校验的话
             * "9222 --user-data-dir=…" 之类的值能把任意开关注进去
             * （同机用户本就能控环境，但别留"环境变量当命令行片段"的口子）。 */
            int okp = 1, pv = 0;
            for (const char *q = dbgport; *q; q++) {
                if (*q < '0' || *q > '9') { okp = 0; break; }
                pv = pv * 10 + (*q - '0');
                if (pv > 65535) { okp = 0; break; }
            }
            if (!okp || pv < 1) {
                printf("APP_WV2_ARGS ignore invalid DS_WEBVIEW_DEBUG_PORT\n");
                dbgport = NULL;
            }
        }
        if (dbgport && dbgport[0]) {
            snprintf(args, sizeof args, "--remote-debugging-port=%d --disable-crash-reporter --disable-breakpad", atoi(dbgport));
            printf("APP_WEBVIEW_DEBUG_PORT %d\n", atoi(dbgport));
        } else {
            snprintf(args, sizeof args, "--disable-crash-reporter --disable-breakpad");
        }
        char envbuf[256];
        snprintf(envbuf, sizeof envbuf, "WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=%s", args);
        _putenv(envbuf);
        printf("APP_WV2_ARGS %s\n", envbuf);   /* 我们到底给没给（CI 诊断证据链的一环） */
        fflush(stdout);
    }
    if (FAILED(create_env(NULL, udf, NULL, &eh))) {
        printf("APP_FALLBACK create env failed\n");
        DestroyWindow(g_hwnd);          /* 触发 WM_DESTROY → web_shutdown_begin + 看门狗 */
        web_shutdown_join(5000);        /* 等后台服务退干净再回退，别和第二次 web_serve 撞车 */
        g_main_done = 1;                /* 看门狗放行：接下来的浏览器回退要这个进程继续活着 */
        exit_scrub(&ld);                /* 界面没起来，自管目录也没用了：清干净再回退 */
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    /* 窗口没了，但进程还不能马上 ExitProcess：服务线程的 cleanup 可能正在等删除作业
     * 跑完（最多 60 秒）。这里 join 它——回收站搬移在后台悄悄收尾，进程随后自然退出。
     * （万一这条自然路径被收尾期的 WebView2 回调卡住，看门狗到点硬退，不会陪它挂。） */
    web_shutdown_join(90000);
    /* 回退只在"界面从没起来过"时才走：界面正常用过、收尾期才冒出的失败标记
     * 不算数——用户是关了窗口要退出，不是要神秘地改开浏览器（那会让进程复活，
     * 实测在本机就是这么把 app_exits_on_close 拖红的）。 */
    if (g_failed && !g_ready) {
        printf("APP_FALLBACK webview init failed\n");
        exit_scrub(&ld);
        return 1;
    }
    /* 看门狗到此为止：删除作业已经收尾（上面 join 过），剩下只有自管目录清理这一件
     * 有限步的工作——再让看门狗硬退，反而会砍在清 profile 的半路上留下半删的残骸。 */
    g_main_done = 1;   /* main 走到头：看门狗收工，不再有硬退的理由 */
    exit_scrub(&ld);
    printf("APP_EXIT\n");
    fflush(stdout);
    (void)g_ready;
    return 0;
}
