/* 弹出 Windows 的"选择文件夹"窗口，把用户选的路径交回来。
 *
 * 为什么必须在服务端做：浏览器出于安全**拿不到本机绝对路径**（<input webkitdirectory> 只给相对路径），
 * 而这个程序的界面是网页、本体是本机进程——所以由本体弹窗、把结果回传给页面。
 *
 * 两条路：
 *   ① 现代版（IFileDialog + FOS_PICKFOLDERS）——就是资源管理器里那个"选择文件夹"窗口，左栏有常用位置、
 *      有面包屑和搜索框；Vista 以后都有。
 *   ② 兜底：经典 SHBrowseForFolder（"浏览文件夹"树形对话框），万一 ① 建不出来还能用。
 *
 * 还有一个必须处理的坑：弹窗是浏览器里的页面触发的，**前台程序是浏览器**，
 * Windows 不允许非前台进程随便抢前台——直接 SetForegroundWindow 会被静默忽略，
 * 表现就是"点了浏览…什么都没发生"（实测：窗口确实建出来了，但压在浏览器后面，截屏都拍不到）。
 * 解法：另起一个看门狗线程，等窗口建好后把自己的线程输入挂到前台线程上再置顶，硬拉出来。 */
#define WIN32_LEAN_AND_MEAN 1
#include "pickdir.h"
#include "fsutil.h"
#include "appwin.h"
#include <windows.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <objbase.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* 把窗口硬拉到最前（见文件头注释） */
static void force_foreground(HWND hwnd)
{
    if (!hwnd) return;
    HWND fg = GetForegroundWindow();
    DWORD fg_tid = fg ? GetWindowThreadProcessId(fg, NULL) : 0;
    DWORD my_tid = GetCurrentThreadId();
    BOOL attached = FALSE;
    if (fg_tid && fg_tid != my_tid) attached = AttachThreadInput(fg_tid, my_tid, TRUE);
    ShowWindow(hwnd, SW_SHOW);
    BringWindowToTop(hwnd);
    SetForegroundWindow(hwnd);
    SetActiveWindow(hwnd);
    if (attached) AttachThreadInput(fg_tid, my_tid, FALSE);
    SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
    SetWindowPos(hwnd, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_SHOWWINDOW);
}

static BOOL CALLBACK enum_vis(HWND hwnd, LPARAM lp)
{
    HWND *out = (HWND *)lp;
    if (!*out && IsWindowVisible(hwnd) && GetWindow(hwnd, GW_OWNER) == NULL) *out = hwnd;
    return TRUE;
}

/* 看门狗：对话框是模态的，Show() 一进去就阻塞，所以只能在别的线程里把窗口揪出来 */
static DWORD WINAPI fg_watchdog(LPVOID arg)
{
    DWORD tid = (DWORD)(ULONG_PTR)arg;
    for (int i = 0; i < 40; i++) {
        Sleep(100);
        HWND h = NULL;
        EnumThreadWindows(tid, enum_vis, (LPARAM)&h);
        if (h) { force_foreground(h); return 0; }
    }
    return 0;
}

static void start_watchdog(void)
{
    HANDLE h = CreateThread(NULL, 0, fg_watchdog, (LPVOID)(ULONG_PTR)GetCurrentThreadId(), 0, NULL);
    if (h) CloseHandle(h);
}

/* ---------- ① 现代版：资源管理器风格的选择文件夹窗口 ---------- */
static int pick_modern(const wchar_t *start, char **out_utf8, char *msg, size_t msgsz)
{
    IFileDialog *dlg = NULL;
    HRESULT hr = CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                  &IID_IFileDialog, (void **)&dlg);
    if (FAILED(hr) || !dlg) return -1;      /* 交给兜底 */

    DWORD opts = 0;
    if (SUCCEEDED(dlg->lpVtbl->GetOptions(dlg, &opts)))
        dlg->lpVtbl->SetOptions(dlg, opts | FOS_PICKFOLDERS | FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
    dlg->lpVtbl->SetTitle(dlg, L"选一个要扫描的文件夹");
    dlg->lpVtbl->SetOkButtonLabel(dlg, L"就扫这个");
    if (start && start[0]) {
        IShellItem *it = NULL;
        if (SUCCEEDED(SHCreateItemFromParsingName(start, NULL, &IID_IShellItem, (void **)&it)) && it) {
            dlg->lpVtbl->SetDefaultFolder(dlg, it);
            dlg->lpVtbl->SetFolder(dlg, it);
            it->lpVtbl->Release(it);
        }
    }
    start_watchdog();
    /* 父窗口优先用应用主窗口：应用模式下控制台是隐藏的，
     * 挂在隐藏窗口上的对话框会被别的窗口压住、用户根本看不见。 */
    HWND owner = (HWND)app_main_hwnd();
    if (!owner) owner = GetConsoleWindow();
    hr = dlg->lpVtbl->Show(dlg, owner);
    int rc = 0;
    if (SUCCEEDED(hr)) {
        IShellItem *item = NULL;
        if (SUCCEEDED(dlg->lpVtbl->GetResult(dlg, &item)) && item) {
            PWSTR psz = NULL;
            if (SUCCEEDED(item->lpVtbl->GetDisplayName(item, SIGDN_FILESYSPATH, &psz)) && psz) {
                char *u = fs_utf16_to_utf8(psz);
                if (u) { if (out_utf8) *out_utf8 = u; else free(u); rc = 1; }
                else rc = -1;
                CoTaskMemFree(psz);
            } else {
                if (msg && msgsz) snprintf(msg, msgsz, "这个位置不是本机磁盘路径（网络位置/虚拟文件夹），换一个再试。");
                rc = -1;
            }
            item->lpVtbl->Release(item);
        }
    }
    dlg->lpVtbl->Release(dlg);
    return rc;
}

/* ---------- ② 兜底：经典"浏览文件夹"树形对话框 ---------- */
static int CALLBACK browse_cb(HWND hwnd, UINT msg, LPARAM lp, LPARAM data)
{
    (void)lp;
    if (msg == BFFM_INITIALIZED) {
        const wchar_t *start = (const wchar_t *)data;
        if (start && start[0]) SendMessageW(hwnd, BFFM_SETSELECTIONW, TRUE, (LPARAM)start);
        force_foreground(hwnd);
    }
    return 0;
}

static int pick_classic(const wchar_t *start, char **out_utf8, char *msg, size_t msgsz)
{
    BROWSEINFOW bi;
    memset(&bi, 0, sizeof bi);
    bi.hwndOwner = (HWND)app_main_hwnd();
    if (!bi.hwndOwner) bi.hwndOwner = GetConsoleWindow();
    bi.lpszTitle = L"选一个要扫描的文件夹";
    bi.ulFlags = BIF_RETURNONLYFSDIRS | BIF_NEWDIALOGSTYLE | BIF_USENEWUI;
    bi.lpfn = browse_cb;
    bi.lParam = (LPARAM)start;
    LPITEMIDLIST idl = SHBrowseForFolderW(&bi);
    if (!idl) return 0;
    int rc = -1;
    wchar_t buf[MAX_PATH + 4];
    buf[0] = 0;
    if (SHGetPathFromIDListW(idl, buf) && buf[0]) {
        char *u = fs_utf16_to_utf8(buf);
        if (u) { if (out_utf8) { *out_utf8 = u; rc = 1; } else free(u); }
    } else if (msg && msgsz) {
        snprintf(msg, msgsz, "这个位置不是本机磁盘路径（网络位置/虚拟文件夹），换一个再试。");
    }
    CoTaskMemFree(idl);
    return rc;
}

/* ---------- 入口 ---------- */
int ds_pick_dir(const char *start_utf8, char **out_utf8, char *msg, size_t msgsz)
{
    if (out_utf8) *out_utf8 = NULL;
    if (msg && msgsz) msg[0] = 0;
    /* BIF_NEWDIALOGSTYLE 与 IFileDialog 都要求公寓模式已初始化 */
    if (FAILED(CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE)))
        return -1;

    wchar_t *start = NULL;
    if (start_utf8 && start_utf8[0]) {
        wchar_t *w = fs_utf8_to_utf16(start_utf8, -1);
        if (w) {
            size_t need = GetFullPathNameW(w, 0, NULL, NULL);
            wchar_t *wa = need ? (wchar_t *)malloc((need + 2) * sizeof(wchar_t)) : NULL;
            if (wa && GetFullPathNameW(w, (DWORD)need + 2, wa, NULL)) start = wa;
            else free(wa);
            free(w);
        }
    }
    int rc = pick_modern(start, out_utf8, msg, msgsz);
    if (rc < 0) rc = pick_classic(start, out_utf8, msg, msgsz);   /* 现代版建不出来就走经典 */
    free(start);
    return rc;
}

/* UI 主循环旗标（见 pickdir.h）：Windows 对话框跑在工作线程上，不依赖主循环——
 * 默认 1（浏览器回退模式没有窗口也照常能弹），appwin 不需要改动。 */
static volatile int g_ui_loop = 1;
void ds_ui_loop_set(int on) { g_ui_loop = on ? 1 : 0; }
int ds_ui_loop_on(void) { return g_ui_loop; }
