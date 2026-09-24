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
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "WebView2.h"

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

/* ---------- 资源里带着的 WebView2Loader.dll：释放到 %LOCALAPPDATA%\cmchen-sonar ---------- */
#define IDR_WV2LOADER 2

static int extract_loader(wchar_t *out_path, size_t out_cch)
{
    /* 先看 exe 同目录有没有（开发时直接拷一份更省事），有就直接用 */
    wchar_t exe[MAX_PATH];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        wchar_t *slash = wcsrchr(exe, L'\\');
        if (slash) {
            wcscpy(slash + 1, L"WebView2Loader.dll");
            if (GetFileAttributesW(exe) != INVALID_FILE_ATTRIBUTES) {
                wcsncpy(out_path, exe, out_cch - 1);
                out_path[out_cch - 1] = 0;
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
    wchar_t dir[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", dir, MAX_PATH)) return -1;
    wcscat(dir, L"\\cmchen-sonar");
    CreateDirectoryW(dir, NULL);
    wchar_t path[MAX_PATH * 2];
    _snwprintf(path, MAX_PATH * 2, L"%s\\WebView2Loader.dll", dir);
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
    }
    g_ready = 1;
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

/* 窗口尺寸换算用的 DPI：有窗口问窗口（跟随它所在屏），没窗口问主屏当前生效值。
 * 逐级退回、全部动态取，老系统不拖累启动也不至于算崩：
 *   ① GetDpiForWindow（Win10 1703+）——最准，问的就是这个窗口所在屏；
 *   ② GetDpiForMonitor（shcore, Win8.1+）——建窗前没有窗口时的主路径。特意不用
 *      GetDpiForSystem：那个拿的是"登录那一刻"的系统 DPI，用户登录后把缩放从 100%
 *      拖到 150% 不注销就还是旧值，修复会失效；GetDpiForMonitor 返回主屏**当前**值；
 *   ③ GetDpiForSystem（Win10 1607+）——shcore 都没有的老机器；
 *   ④ GetDeviceCaps——最后兜底，都不行按 96（=不缩放，行为同修复前）。 */
static int dpi_now(HWND h)
{
    typedef UINT (WINAPI *PfnGfw)(HWND);
    typedef UINT (WINAPI *PfnGfs)(void);
    typedef HRESULT (WINAPI *PfnGdm)(HMONITOR, int, UINT *, UINT *);
    HMODULE u = GetModuleHandleW(L"user32.dll");
    if (u && h) {
        PfnGfw pfw = (PfnGfw)(void *)GetProcAddress(u, "GetDpiForWindow");
        if (pfw) { UINT d = pfw(h); if (d > 0) return (int)d; }
    }
    HMODULE sc = LoadLibraryW(L"shcore.dll");
    if (sc) {
        PfnGdm pg = (PfnGdm)(void *)GetProcAddress(sc, "GetDpiForMonitor");
        if (pg) {
            POINT pt = { 0, 0 };
            HMONITOR mon = MonitorFromPoint(pt, MONITOR_DEFAULTTOPRIMARY);
            UINT dx = 0, dy = 0;
            if (mon && SUCCEEDED(pg(mon, 0 /* MDT_EFFECTIVE_DPI */, &dx, &dy)) && dx > 0) {
                FreeLibrary(sc);
                return (int)dx;
            }
        }
        FreeLibrary(sc);
    }
    if (u) {
        PfnGfs pfs = (PfnGfs)(void *)GetProcAddress(u, "GetDpiForSystem");
        if (pfs) { UINT d = pfs(); if (d > 0) return (int)d; }
    }
    HDC dc = GetDC(h);                       /* h 为 NULL 时是屏幕 DC */
    int d = 0;
    if (dc) { d = GetDeviceCaps(dc, LOGPIXELSX); ReleaseDC(h, dc); }
    return d > 0 ? d : 96;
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
             * 再钳到工作区：屏幕比最小值还小时（1024×768 @125% 就会）不许把窗口顶出屏幕。 */
            int d = dpi_now(h);
            int minw = MulDiv(900, d, 96), minh = MulDiv(620, d, 96);
            RECT wa;
            if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
                if (minw > wa.right - wa.left) minw = wa.right - wa.left;
                if (minh > wa.bottom - wa.top) minh = wa.bottom - wa.top;
            }
            mm->ptMinTrackSize.x = minw;
            mm->ptMinTrackSize.y = minh;
            return 0;
        }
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
            if (g_ctl) { g_ctl->lpVtbl->Close(g_ctl); g_ctl = NULL; }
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

/* 已经有了就把旧窗口拎到前面，别开第二个（重复双击不该开出一堆窗口） */
static HWND find_existing(void)
{
    static const wchar_t *cls = L"SonarApp";
    return FindWindowW(cls, NULL);
}

int app_run(void)
{
    SetConsoleOutputCP(65001);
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
        printf("APP_FALLBACK server not ready\n");
        return 1;
    }
    printf("APP_SERVE %s\n", g_url);
    fflush(stdout);

    enable_dpi_awareness();
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);

    WNDCLASSEXW wc;
    memset(&wc, 0, sizeof wc);
    wc.cbSize = sizeof wc;
    wc.lpfnWndProc = WndProc;
    wc.hInstance = GetModuleHandleW(NULL);
    wc.lpszClassName = L"SonarApp";
    wc.hCursor = LoadCursorW(NULL, (LPCWSTR)IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.hIcon = LoadIconW(wc.hInstance, MAKEINTRESOURCEW(1));
    wc.hIconSm = wc.hIcon;
    RegisterClassExW(&wc);
    /* 居中显示：按工作区算，别盖住任务栏。
     * 1240×860 是 96DPI 的设计值，按主屏 DPI 换算成物理像素——高缩放机器（Win10 笔记本
     * 常见 150%）若也开 1240 物理像素，页面视口只剩 ≈816 CSS px，跌破 style.css 的 920px
     * 断点、目录栏翻成顶部横条。换算后各缩放档打开的页面宽度都和 100% 机器一致。
     * 同时钳到工作区：屏幕装不下（1366×768 类小屏）就贴边居中，不许 y 算成负值顶出屏幕。 */
    RECT wa;
    int d = dpi_now(NULL);
    int w = MulDiv(1240, d, 96), h = MulDiv(860, d, 96);
    if (SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0)) {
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
    ShowWindow(g_hwnd, SW_SHOW);
    UpdateWindow(g_hwnd);
    /* 黑窗藏起来：这是个应用窗口，不该同时杵着一个控制台。调试时设 DS_CONSOLE=1 留着 */
    const char *keepc = getenv("DS_CONSOLE");
    if (!(keepc && keepc[0] == '1')) {
        HWND con = GetConsoleWindow();
        if (con) ShowWindow(con, SW_HIDE);
    }

    /* 用户数据目录放 LOCALAPPDATA（正常应用该有的位置），不在程序目录留东西 */
    wchar_t udf[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", udf, MAX_PATH)) udf[0] = 0;
    wcscat(udf, L"\\cmchen-sonar");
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
        if (wpid) { wcscat(udf, wpid); free(wpid); }
    } else {
        wcscat(udf, L"\\wv2");
    }
    CreateDirectoryW(udf, NULL);

    static ICoreWebView2CreateCoreWebView2EnvironmentCompletedHandler eh;
    eh.lpVtbl = &g_envvt;
    /* 调试口走官方支持的环境变量：自造 ICoreWebView2EnvironmentOptions 对象行不通——
     * 运行时来 QI 的是 Options7 那一代接口，自造的对象答不上来，环境直接建不出来（实测踩过）。 */
    const char *dbgport = getenv("DS_WEBVIEW_DEBUG_PORT");
    if (dbgport && dbgport[0]) {
        char envbuf[128];
        snprintf(envbuf, sizeof envbuf, "WEBVIEW2_ADDITIONAL_BROWSER_ARGUMENTS=--remote-debugging-port=%s", dbgport);
        _putenv(envbuf);
        printf("APP_WEBVIEW_DEBUG_PORT %s\n", dbgport);
        printf("APP_WV2_ARGS %s\n", envbuf);   /* 我们到底给没给（CI 诊断证据链的一环） */
        fflush(stdout);
    }
    if (FAILED(create_env(NULL, udf, NULL, &eh))) {
        printf("APP_FALLBACK create env failed\n");
        DestroyWindow(g_hwnd);          /* 触发 WM_DESTROY → web_shutdown_begin */
        web_shutdown_join(5000);        /* 等后台服务退干净再回退，别和第二次 web_serve 撞车 */
        return 1;
    }

    MSG msg;
    while (GetMessageW(&msg, NULL, 0, 0)) { TranslateMessage(&msg); DispatchMessageW(&msg); }
    /* 窗口没了，但进程还不能马上 ExitProcess：服务线程的 cleanup 可能正在等删除作业
     * 跑完（最多 60 秒）。这里 join 它——回收站搬移在后台悄悄收尾，进程随后自然退出。 */
    web_shutdown_join(90000);
    if (g_failed) { printf("APP_FALLBACK webview init failed\n"); return 1; }
    printf("APP_EXIT\n");
    fflush(stdout);
    (void)g_ready;
    return 0;
}
