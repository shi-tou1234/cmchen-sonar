/* Windows 实现平台层。这里是全工程仅有的两处 #ifdef 平台分支之一（另一处是 plat_posix.c）。
 *
 * 从 v1.0 起这个项目的"路径约定"就是：内存里 UTF-8 + '/'，只在调系统 API 的那一刻转本地形式。
 * 移植时这条约定一个字都不用改，所以这里的工作主要是把原来散在 scan.c / trash.c /
 * pickdir.c / webserver.c 里的 Win32 调用收拢成窄接口，行为保持逐字不变。
 */
#include "plat.h"
#include "pathutil.h"
#include "netcompat.h"

#if DS_OS_WINDOWS

#include "fsutil.h"
#include <windows.h>
#include <bcrypt.h>
#include <shellapi.h>
#include <tlhelp32.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ==================== 线程 ==================== */
int plat_thread_start(PlatThread *t, PlatThreadFn fn, void *arg)
{
    if (!t) return 0;
    HANDLE h = CreateThread(NULL, 0, fn, arg, 0, NULL);
    if (!h) return 0;
    t->h = (intptr_t)h;
    return 1;
}

void plat_thread_dispose(PlatThread *t)
{
    if (t && t->h) { CloseHandle((HANDLE)t->h); t->h = 0; }
}

int plat_thread_join(PlatThread *t, int timeout_ms)
{
    if (!t || !t->h) return -1;
    DWORD r = WaitForSingleObject((HANDLE)t->h, timeout_ms < 0 ? INFINITE : (DWORD)timeout_ms);
    if (r == WAIT_OBJECT_0) { CloseHandle((HANDLE)t->h); t->h = 0; return 1; }
    if (r == WAIT_TIMEOUT) return 0;
    return -1;
}

void plat_thread_detach(PlatThread *t)
{
    /* Windows 线程句柄不 join 也不影响退出（进程结束时系统回收），关掉句柄即可 */
    plat_thread_dispose(t);
}

/* ==================== 互斥量 ==================== */
void plat_mutex_init(PlatMutex *m)    { if (m) InitializeCriticalSection((CRITICAL_SECTION *)m->o); }
void plat_mutex_destroy(PlatMutex *m) { if (m) DeleteCriticalSection((CRITICAL_SECTION *)m->o); }
void plat_mutex_lock(PlatMutex *m)    { if (m) EnterCriticalSection((CRITICAL_SECTION *)m->o); }
void plat_mutex_unlock(PlatMutex *m)  { if (m) LeaveCriticalSection((CRITICAL_SECTION *)m->o); }

/* ==================== 原子操作 ==================== */
long plat_atomic_cas(volatile long *p, long newv, long oldv)
{
    return (long)InterlockedCompareExchange((volatile LONG *)p, (LONG)newv, (LONG)oldv);
}
void plat_atomic_set(volatile long *p, long v) { InterlockedExchange((volatile LONG *)p, (LONG)v); }
long plat_atomic_get(volatile long *p)         { return (long)InterlockedCompareExchange((volatile LONG *)p, 0, 0); }
long plat_atomic_add(volatile long *p, long v) { return (long)InterlockedExchangeAdd((volatile LONG *)p, (LONG)v); }

int plat_cpu_count(void)
{
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    return si.dwNumberOfProcessors > 0 ? (int)si.dwNumberOfProcessors : 1;
}

/* ==================== 时间 ==================== */
uint64_t plat_now_ms(void) { return (uint64_t)GetTickCount64(); }
void plat_sleep_ms(int ms) { if (ms > 0) Sleep((DWORD)ms); }

/* ==================== 路径 ==================== */
int plat_path_is_abs(const char *p)
{
    if (!p || !p[0]) return 0;
    if (p[0] == '/' || p[0] == '\\') return 1;
    return (p[1] == ':') ? 1 : 0;
}

char *plat_abs_path(const char *p)
{
    if (!p) return NULL;
    wchar_t *w = fs_utf8_to_utf16(p, -1);
    if (!w) return NULL;
    DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *wa = need ? (wchar_t *)malloc(((size_t)need + 2) * sizeof(wchar_t)) : NULL;
    char *out = NULL;
    if (wa && GetFullPathNameW(w, need + 2, wa, NULL)) out = fs_utf16_to_utf8(wa);
    free(wa);
    free(w);
    if (!out) return NULL;
    for (char *q = out; *q; q++) if (*q == '\\') *q = '/';   /* 统一成 '/' 风格 */
    path_strip_trailing_sep(out);
    return out;
}

int plat_path_is_root(const char *abs_utf8)
{
    if (!abs_utf8) return 0;
    size_t l = strlen(abs_utf8);
    if (l == 1 && abs_utf8[0] == '/') return 1;
    if (l == 2 && abs_utf8[1] == ':') return 1;                       /* "C:" */
    if (l == 3 && abs_utf8[1] == ':' && abs_utf8[2] == '/') return 1; /* "C:/" */
    return 0;
}

void plat_path_native(char *p)
{
    if (!p) return;
    for (; *p; p++) if (*p == '/') *p = '\\';
}

/* ==================== 目录枚举 ==================== */
struct PlatDir {
    HANDLE h;
    WIN32_FIND_DATAW fd;
    int pending;    /* 第一个结果已在 fd 里（FindFirst 的语义） */
    int done;
    int errored;    /* 结束是因为出错，而不是读完了 */
};

PlatDir *plat_dir_open(const char *dir_utf8)
{
    if (!dir_utf8 || !dir_utf8[0]) return NULL;
    wchar_t *pat = fs_to_extended(dir_utf8);
    if (!pat) return NULL;
    size_t l = wcslen(pat);
    wchar_t *with = (wchar_t *)realloc(pat, (l + 3) * sizeof(wchar_t));
    if (!with) { free(pat); return NULL; }
    wcscpy(with + l, L"\\*");
    PlatDir *d = (PlatDir *)calloc(1, sizeof(PlatDir));
    if (!d) { free(with); return NULL; }
    /* FindExInfoBasic + LARGE_FETCH：不取 8.3 短名、一次拿一批目录项——这是这个项目
     * 扫描速度的地基，移植到 POSIX 后换成了 readdir 的批量缓冲（见 plat_posix.c）。 */
    d->h = FindFirstFileExW(with, FindExInfoBasic, &d->fd, FindExSearchNameMatch, NULL,
                            FIND_FIRST_EX_LARGE_FETCH);
    free(with);
    if (d->h == INVALID_HANDLE_VALUE) { free(d); return NULL; }
    d->pending = 1;
    return d;
}

int plat_dir_next(PlatDir *d, PlatEntry *out)
{
    if (!d || d->done || !out) return 0;
    if (!d->pending) {
        if (!FindNextFileW(d->h, &d->fd)) {
            /* 读到非"没有更多文件"的错误时算 denied——由调用方按 plat_dir_error 判断 */
            if (GetLastError() != ERROR_NO_MORE_FILES) d->errored = 1;
            d->done = 1;
            return 0;
        }
    }
    d->pending = 0;
    if (d->fd.cFileName[0] == L'.' &&
        (d->fd.cFileName[1] == 0 || (d->fd.cFileName[1] == L'.' && d->fd.cFileName[2] == 0)))
        return plat_dir_next(d, out);   /* 跳过 . 与 .. */
    char *nm = fs_utf16_to_utf8(d->fd.cFileName);
    if (!nm) return plat_dir_next(d, out);
    out->name = nm;
    out->size = ((uint64_t)d->fd.nFileSizeHigh << 32) | (uint64_t)d->fd.nFileSizeLow;
    out->is_dir = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    out->is_reparse = (d->fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    return 1;
}

int plat_dir_error(const PlatDir *d) { return d ? d->errored : 0; }

void plat_dir_close(PlatDir *d)
{
    if (!d) return;
    if (d->h && d->h != INVALID_HANDLE_VALUE) FindClose(d->h);
    free(d);
}

/* ==================== 文件系统 ==================== */
int plat_stat(const char *utf8, uint64_t *size, int *is_dir, int *is_reparse)
{
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fad;
    int ok = GetFileAttributesExW(e, GetFileExInfoStandard, &fad) ? 1 : 0;
    free(e);
    if (!ok) return 0;
    if (size) *size = ((uint64_t)fad.nFileSizeHigh << 32) | (uint64_t)fad.nFileSizeLow;
    if (is_dir) *is_dir = (fad.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
    if (is_reparse) *is_reparse = (fad.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
    return 1;
}

int plat_exists(const char *utf8)
{
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    DWORD a = GetFileAttributesW(e);
    free(e);
    return a != INVALID_FILE_ATTRIBUTES;
}

FILE *plat_fopen(const char *utf8, const char *mode)
{
    wchar_t *wp = fs_utf8_to_utf16(utf8, -1);
    if (!wp) return NULL;
    wchar_t wm[8];
    int i = 0;
    for (; mode[i] && i < 7; i++) wm[i] = (wchar_t)(unsigned char)mode[i];
    wm[i] = 0;
    FILE *f = _wfopen(wp, wm);
    free(wp);
    return f;
}

int plat_fseek(FILE *f, uint64_t off) { return _fseeki64(f, (__int64)off, SEEK_SET) == 0; }
uint64_t plat_ftell(FILE *f)          { __int64 p = _ftelli64(f); return p < 0 ? 0 : (uint64_t)p; }

int plat_mkdir(const char *utf8)
{
    wchar_t *w = fs_utf8_to_utf16(utf8, -1);
    if (!w) return 0;
    int ok = CreateDirectoryW(w, NULL) ? 1 : 0;
    free(w);
    return ok;
}

int plat_rmdir(const char *utf8)
{
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    int ok = RemoveDirectoryW(e) ? 1 : 0;
    free(e);
    return ok;
}

int plat_unlink(const char *utf8)
{
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    int ok = DeleteFileW(e) ? 1 : 0;
    free(e);
    return ok;
}

int plat_rename_replace(const char *from_utf8, const char *to_utf8)
{
    wchar_t *a = fs_utf8_to_utf16(from_utf8, -1);
    wchar_t *b = fs_utf8_to_utf16(to_utf8, -1);
    int ok = 0;
    if (a && b) ok = MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) ? 1 : 0;
    free(a); free(b);
    return ok;
}

int plat_clear_readonly(const char *utf8)
{
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    DWORD a = GetFileAttributesW(e);
    int ok = 0;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
        ok = SetFileAttributesW(e, a & ~(DWORD)FILE_ATTRIBUTE_READONLY) ? 1 : 0;
    free(e);
    return ok;
}

int plat_file_id(const char *utf8, uint64_t out[2])
{
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    HANDLE h = CreateFileW(e, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(e);
    if (h == INVALID_HANDLE_VALUE) return 0;
    BY_HANDLE_FILE_INFORMATION fi;
    int ok = GetFileInformationByHandle(h, &fi) ? 1 : 0;
    CloseHandle(h);
    if (!ok) return 0;
    out[0] = (uint64_t)fi.dwVolumeSerialNumber;
    out[1] = ((uint64_t)fi.nFileIndexHigh << 32) | (uint64_t)fi.nFileIndexLow;
    return 1;
}

/* ==================== 卷 / 盘 ==================== */
int plat_fixed_roots(char ***out, int *n)
{
    if (!out || !n) return -1;
    wchar_t buf[1024];
    DWORD got = GetLogicalDriveStringsW(1024, buf);
    if (got == 0 || got > 1024) return -1;
    char **arr = NULL;
    int cnt = 0;
    for (DWORD i = 0; buf[i]; i += (DWORD)wcslen(buf + i) + 1) {
        if (GetDriveTypeW(buf + i) != DRIVE_FIXED) continue;   /* 跳过光驱/网络盘/U盘 */
        char *u = fs_utf16_to_utf8(buf + i);
        if (!u) continue;
        char **na = (char **)realloc(arr, ((size_t)cnt + 1) * sizeof(char *));
        if (!na) { free(u); plat_free_roots(arr, cnt); return -1; }
        arr = na;
        arr[cnt++] = u;
    }
    if (cnt < 1) { plat_free_roots(arr, cnt); return -1; }
    *out = arr;
    *n = cnt;
    return 0;
}

void plat_free_roots(char **roots, int n)
{
    if (!roots) return;
    for (int i = 0; i < n; i++) free(roots[i]);
    free(roots);
}

int plat_quick_plan(char **root_out, char ***excluded_out, int *nexcluded_out)
{
    /* 快速扫描 = C 盘整盘，但整棵跳过 C:\Windows\（拍板 3）。
     * 前缀匹配在扫描层做，规则=目录全路径等于前缀或前缀+分隔符，大小写不敏感。 */
    static const char *const QUICK_EXCLUDED[] = { "C:\\Windows\\" };
    if (!root_out) return -1;
    char *root = (char *)malloc(4);
    if (!root) return -1;
    strcpy(root, "C:\\");
    *root_out = root;
    if (excluded_out && nexcluded_out) {
        int n = (int)(sizeof(QUICK_EXCLUDED) / sizeof(QUICK_EXCLUDED[0]));
        char **ex = (char **)calloc((size_t)n, sizeof(char *));
        if (!ex) { free(root); *root_out = NULL; return -1; }
        for (int i = 0; i < n; i++) {
            ex[i] = (char *)malloc(strlen(QUICK_EXCLUDED[i]) + 1);
            if (!ex[i]) { plat_free_roots(ex, i); free(root); *root_out = NULL; return -1; }
            strcpy(ex[i], QUICK_EXCLUDED[i]);
        }
        *excluded_out = ex;
        *nexcluded_out = n;
    }
    return 0;
}

int plat_volume_space(const char *root_utf8, uint64_t *total, uint64_t *free_bytes)
{
    wchar_t *w = fs_utf8_to_utf16(root_utf8, -1);
    if (!w) return 0;
    ULARGE_INTEGER a, b, c;
    int ok = GetDiskFreeSpaceExW(w, &a, &b, &c) ? 1 : 0;
    free(w);
    if (!ok) return 0;
    if (total) *total = b.QuadPart;
    if (free_bytes) *free_bytes = c.QuadPart;
    return 1;
}

int plat_path_recyclable(const char *abs_utf8, char *why, size_t whyn)
{
    if (why && whyn) why[0] = 0;
    size_t l = abs_utf8 ? strlen(abs_utf8) : 0;
    if (l >= 2 && abs_utf8[1] == ':' && (l == 2 || abs_utf8[2] == '/' || abs_utf8[2] == '\\')) {
        wchar_t root[4] = { (wchar_t)abs_utf8[0], L':', L'\\', 0 };
        if (GetDriveTypeW(root) != DRIVE_FIXED) {
            if (why) snprintf(why, whyn, "这个位置在 U 盘/移动盘/网络盘上。这类盘没有回收站，本程序不提供直接删除——宁可删不掉，也不会真的毁掉东西。");
            return 0;
        }
        wchar_t probe[64];
        wcscpy(probe, L"\\\\?\\");
        wcscat(probe, root);
        wcscat(probe, L"$Recycle.Bin");
        if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) {
            if (why) snprintf(why, whyn, "这块盘的回收站被关掉了（找不到 $Recycle.Bin）。可以手动删除，或在系统设置里恢复该盘的回收站后重试。");
            return 0;
        }
        return 1;
    }
    if (why) snprintf(why, whyn, "这个位置不是普通本地磁盘路径（网络位置没有回收站），本程序不提供直接删除。");
    return 0;
}

/* ==================== 其它系统能力 ==================== */
int plat_open_path(const char *abs_utf8)
{
    wchar_t *w = fs_utf8_to_utf16(abs_utf8, -1);
    if (!w) return 0;
    uint64_t sz = 0;
    int is_dir = 0;
    plat_stat(abs_utf8, &sz, &is_dir, NULL);
    int ok;
    if (is_dir) {
        ok = (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
    } else {
        /* 文件要在资源管理器里"选中"它，而不是直接打开它 */
        wchar_t *args = (wchar_t *)malloc((wcslen(w) + 12) * sizeof(wchar_t));
        ok = 0;
        if (args) {
            wcscpy(args, L"/select,\"");
            wcscat(args, w);
            wcscat(args, L"\"");
            ok = (INT_PTR)ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL) > 32;
            free(args);
        }
    }
    free(w);
    return ok;
}

int plat_open_url(const char *url_utf8)
{
    return (INT_PTR)ShellExecuteA(NULL, "open", url_utf8, NULL, NULL, SW_SHOWNORMAL) > 32;
}

char *plat_exe_path(void)
{
    wchar_t buf[MAX_PATH + 2];
    DWORD n = GetModuleFileNameW(NULL, buf, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return NULL;
    char *u = fs_utf16_to_utf8(buf);
    if (!u) return NULL;
    for (char *q = u; *q; q++) if (*q == '\\') *q = '/';
    return u;
}

void plat_hide_console(void)
{
    HWND c = GetConsoleWindow();
    if (c) ShowWindow(c, SW_HIDE);
}

void plat_console_init(const char *title)
{
    /* 控制台按 UTF-8 显示：不然 SERVE 行里的中文路径会乱码 */
    SetConsoleOutputCP(65001);
    if (title) {
        wchar_t *w = fs_utf8_to_utf16(title, -1);
        if (w) { SetConsoleTitleW(w); free(w); }
    }
}

char *plat_temp_dir(void)
{
    char buf[MAX_PATH + 32];
    if (!GetTempPathA(MAX_PATH, buf)) return NULL;
    size_t l = strlen(buf);
    if (l == 0) return NULL;
    if (buf[l - 1] != '\\' && buf[l - 1] != '/') {
        if (l + 2 > sizeof buf) return NULL;
        buf[l++] = '/';
        buf[l] = 0;
    }
    for (size_t i = 0; i < l; i++) if (buf[i] == '\\') buf[i] = '/';
    char *out = (char *)malloc(l + 1);
    if (out) memcpy(out, buf, l + 1);
    return out;
}

int plat_mtime_str(const char *utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    wchar_t *e = fs_to_extended(utf8);
    if (!e) return 0;
    WIN32_FILE_ATTRIBUTE_DATA fa;
    int ok = GetFileAttributesExW(e, GetFileExInfoStandard, &fa) ? 1 : 0;
    free(e);
    if (!ok) return 0;
    FILETIME ft;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&fa.ftLastWriteTime, &ft);
    FileTimeToSystemTime(&ft, &st);
    if (out) snprintf(out, outsz, "%04d-%02d-%02d %02d:%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute);
    return 1;
}

int plat_random_bytes(void *buf, size_t n)
{
    if (!buf || n == 0) return 0;
    /* 系统 CSPRNG：不自己造随机数发生器，那种东西写错了看不出来 */
    return BCryptGenRandom(NULL, (PUCHAR)buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0 ? 1 : 0;
}

int plat_open_recycle_bin(void)
{
    /* shell:RecycleBinFolder 是资源管理器里那个"回收站"虚拟文件夹 */
    return (INT_PTR)ShellExecuteW(NULL, L"open", L"shell:RecycleBinFolder", NULL, NULL, SW_SHOWNORMAL) > 32;
}

/* ==================== 反调试 ==================== */
/* 常见逆向工具进程名（小写子串）。命中就拒绝解密——正常用户不会开着这些。
 * 万一误判（自己也开着一个），设 DS_NO_TOOL_SCAN=1 可以跳过这项。 */
static const char *const RE_TOOLS[] = {
    /* 只列"专门用来逆向/调试/转储"的：进程浏览器（Process Hacker 之类）不列在内，
     * 免得好心用户开着任务管理器式的工具就起不来。 */
    "x64dbg", "x32dbg", "windbg", "ollydbg",
    "ida64", "idaq64", "idaw64", "idapro",
    "ghidra", "cheatengine", "scylla", "megadumper", "extreme dumper",
    "binary ninja", "radare2", "x96dbg", NULL
};

static int re_tool_running(void)
{
    if (getenv("DS_NO_TOOL_SCAN")) return 0;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    PROCESSENTRY32W pe;
    memset(&pe, 0, sizeof pe);
    pe.dwSize = sizeof pe;
    if (!Process32FirstW(snap, &pe)) { CloseHandle(snap); return 0; }
    int hit = 0;
    do {
        char name[260];
        WideCharToMultiByte(CP_UTF8, 0, pe.szExeFile, -1, name, sizeof name, NULL, NULL);
        for (int i = 0; name[i]; i++) if (name[i] >= 'A' && name[i] <= 'Z') name[i] = (char)(name[i] + 32);
        for (int t = 0; RE_TOOLS[t] && !hit; t++)
            if (strstr(name, RE_TOOLS[t])) hit = 1;
    } while (!hit && Process32NextW(snap, &pe));
    CloseHandle(snap);
    return hit;
}

/* 有没有人给我们下硬件断点（DR0-DR3）——断在解密处是 dump 明文的常见手法 */
static int hw_breakpoints(void)
{
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snap == INVALID_HANDLE_VALUE) return 0;
    DWORD self = GetCurrentProcessId(), self_tid = GetCurrentThreadId();
    THREADENTRY32 te;
    memset(&te, 0, sizeof te);
    te.dwSize = sizeof te;
    int hit = 0;
    if (Thread32First(snap, &te)) {
        do {
            if (te.th32OwnerProcessID != self || te.th32ThreadID == self_tid) continue;
            HANDLE th = OpenThread(THREAD_GET_CONTEXT | THREAD_QUERY_INFORMATION, FALSE, te.th32ThreadID);
            if (!th) continue;
            CONTEXT ctx;
            memset(&ctx, 0, sizeof ctx);
            ctx.ContextFlags = CONTEXT_DEBUG_REGISTERS;
            if (GetThreadContext(th, &ctx)) {
                if (ctx.Dr0 || ctx.Dr1 || ctx.Dr2 || ctx.Dr3) hit = 1;
            }
            CloseHandle(th);
        } while (!hit && Thread32Next(snap, &te));
    }
    CloseHandle(snap);
    return hit;
}

int plat_debugger_present(void)
{
    if (IsDebuggerPresent()) return 1;
    BOOL remote = FALSE;
    if (CheckRemoteDebuggerPresent(GetCurrentProcess(), &remote) && remote) return 1;
    /* NtQueryInformationProcess 动态取用（不写进导入表，静态看不出我们在查调试器） */
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (nt) {
        typedef LONG (WINAPI *PfnQip)(HANDLE, ULONG, PVOID, ULONG, PULONG);
        PfnQip qip = (PfnQip)(void *)GetProcAddress(nt, "NtQueryInformationProcess");
        if (qip) {
            ULONG_PTR v = 0;
            ULONG ret = 0;
            if (qip(GetCurrentProcess(), 7, &v, sizeof v, &ret) >= 0 && v) return 1;   /* ProcessDebugPort */
            v = 0;
            if (qip(GetCurrentProcess(), 30, &v, sizeof v, &ret) >= 0 && v) return 1;  /* ProcessDebugObjectHandle */
            ULONG flags = 1;                                                          /* ProcessDebugFlags */
            if (qip(GetCurrentProcess(), 31, &flags, sizeof flags, &ret) >= 0 && flags == 0) return 1;
        }
    }
    if (hw_breakpoints()) return 1;
    if (re_tool_running()) return 1;
    return 0;
}

void plat_hide_thread_from_debugger(void)
{
    HMODULE nt = GetModuleHandleA("ntdll.dll");
    if (!nt) return;
    typedef LONG (WINAPI *PfnSit)(HANDLE, ULONG, PVOID, ULONG);
    PfnSit sit = (PfnSit)(void *)GetProcAddress(nt, "NtSetInformationThread");
    if (sit) sit(GetCurrentThread(), 0x11 /*ThreadHideFromDebugger*/, NULL, 0);
}

/* ==================== 网络（见 netcompat.h） ==================== */
int plat_net_startup(void)
{
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 1 : 0;
}

void plat_net_cleanup(void) { WSACleanup(); }

int plat_net_set_reuseaddr(plat_socket s)
{
    BOOL reuse = TRUE;
    return setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&reuse, sizeof reuse) == 0;
}

int plat_net_set_timeout(plat_socket s, int ms)
{
    DWORD tv = (DWORD)ms;
    return setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv) == 0 &&
           setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv) == 0;
}

int plat_net_select_nfds(plat_socket s) { (void)s; return 0; }   /* Windows 忽略该参数 */

int plat_net_err_wouldblock(int e)
{
    return e == WSAEWOULDBLOCK || e == WSAEINTR;
}

#endif /* DS_OS_WINDOWS */
