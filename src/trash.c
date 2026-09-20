/* 回收站删除的唯一入口：全工程只有这里碰删除语义，且永远 FOF_ALLOWUNDO。
 *
 * 老版本删不掉只会回一句内部话（path not found / shell trash failed）。现在把
 * "删不掉"拆成可对症的几类，并自动抢救一轮：
 *   1 规整路径（去尾部分隔符 / 分隔符统一 / 绝对化）
 *   2 用 \\?\ 长路径前缀查存在性 —— 260 字符以上也不会假报"找不到"
 *   3 预检该卷回收站是否可用（不可用就拒绝，绝不退化成永久删除）
 *   4 首次尝试删除（shell 的 FO_DELETE + FOF_ALLOWUNDO）
 *   5 失败 → 递归清只读属性 + 等 250ms（杀软扫描、刚关闭的句柄都是瞬时占用）→ 再试
 *   6 仍失败 → 把 shell 错误码翻译成人话返回（含"被谁占用"这类可操作提示） */
#define WIN32_LEAN_AND_MEAN 1
#include "trash.h"
#include "fsutil.h"
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <restartmanager.h>   /* 只为了 RM_PROCESS_INFO 等类型定义；函数是运行时从 DLL 里取的 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

/* COM 是"按线程"初始化的：删除现在跑在后台工作线程上，用一个全局标志会让第二个线程
 * 误以为已经初始化过。每次都调一遍最省心（同线程重复调用只会返回 S_FALSE）。 */
static void com_init(void)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
}

static void set_msg(char *msg, size_t n, const char *text)
{
    if (msg && n) snprintf(msg, n, "%s", text);
}

/* ---------- 路径规整：UTF-8 → 绝对宽路径（不含 \\?\ 前缀） ---------- */
static wchar_t *normalize(const char *path_utf8)
{
    if (!path_utf8) return NULL;
    wchar_t *w = fs_utf8_to_utf16(path_utf8, -1);
    if (!w) return NULL;
    size_t wl = wcslen(w);
    while (wl > 0 && (w[wl - 1] == L' ' || w[wl - 1] == L'\t')) w[--wl] = 0;
    while (wl > 3 && (w[wl - 1] == L'\\' || w[wl - 1] == L'/')) w[--wl] = 0; /* 尾部斜杠会骗到 shell */
    for (size_t i = 0; i < wl; i++) if (w[i] == L'/') w[i] = L'\\';
    DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
    if (need == 0) { free(w); return NULL; }
    wchar_t *full = (wchar_t *)malloc(((size_t)need + 2) * sizeof(wchar_t));
    if (!full) { free(w); return NULL; }
    DWORD got = GetFullPathNameW(w, need + 2, full, NULL);
    free(w);
    if (got == 0 || got > need + 1) { free(full); return NULL; }
    size_t fl = wcslen(full);
    while (fl > 3 && full[fl - 1] == L'\\') full[--fl] = 0;
    return full;
}

/* 加 \\?\ 前缀（长路径安全）；调用方 free */
static wchar_t *extended(const wchar_t *full)
{
    size_t l = wcslen(full);
    if (l >= 4 && full[0] == L'\\' && full[1] == L'\\' && full[2] == L'?' && full[3] == L'\\') {
        wchar_t *c = (wchar_t *)malloc((l + 1) * sizeof(wchar_t));
        if (c) memcpy(c, full, (l + 1) * sizeof(wchar_t));
        return c;
    }
    wchar_t *out = (wchar_t *)malloc((l + 5) * sizeof(wchar_t));
    if (!out) return NULL;
    out[0] = L'\\'; out[1] = L'\\'; out[2] = L'?'; out[3] = L'\\';
    memcpy(out + 4, full, (l + 1) * sizeof(wchar_t));
    return out;
}

static DWORD attrs_ext(const wchar_t *full)
{
    wchar_t *e = extended(full);
    if (!e) return INVALID_FILE_ATTRIBUTES;
    DWORD a = GetFileAttributesW(e);
    free(e);
    return a;
}

/* 递归清只读属性（只读文件是 shell 删不掉的头号原因）。
 * 预算卡两道：条数 + 墙钟。这段是"抢救"不是"扫描"，绝不能为了它让用户等在那儿——
 * HTTP 是单线程的，这里多花几秒，页面上的进度、心跳、其它按钮就全部堵住，
 * 表现就是"点了删除之后整个页面像死了一样"。 */
static void clear_readonly_walk(const wchar_t *full, int depth, long *budget, uint64_t deadline)
{
    if (depth > 64 || *budget <= 0 || GetTickCount64() > deadline) return;
    DWORD a = attrs_ext(full);
    if (a == INVALID_FILE_ATTRIBUTES) return;
    if (a & FILE_ATTRIBUTE_READONLY) SetFileAttributesW(full, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) return;
    /* 一律 wcscpy/wcscat 拼路径，不用 swprintf：MinGW 的 swprintf 按 MSVCRT 语义把 %s
     * 当窄字符串，宽路径进去会被截到第一个字节就断——它拼出来的路径是残的，白白"找不到"。 */
    wchar_t *pat = (wchar_t *)malloc((wcslen(full) + 3) * sizeof(wchar_t));
    if (!pat) return;
    wcscpy(pat, full);
    wcscat(pat, L"\\*");
    wchar_t *pe = extended(pat);
    free(pat);
    if (!pe) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pe, &fd);
    free(pe);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (--(*budget) <= 0) break;
        size_t need = wcslen(full) + wcslen(fd.cFileName) + 2;
        wchar_t *child = (wchar_t *)malloc(need * sizeof(wchar_t));
        if (!child) break;
        wcscpy(child, full);
        wcscat(child, L"\\");
        wcscat(child, fd.cFileName);
        clear_readonly_walk(child, depth + 1, budget, deadline);
        free(child);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

/* 该卷的回收站能不能用。用不了就明确拒绝——绝不退化成"永久删除"（本程序的红线）。 */
static int volume_recyclable(const wchar_t *full, char *why, size_t whyn)
{
    if (full[0] && full[1] == L':' && (full[2] == L'\\' || full[2] == 0)) {
        wchar_t root[4] = { full[0], L':', L'\\', 0 };
        if (GetDriveTypeW(root) != DRIVE_FIXED) {
            set_msg(why, whyn, "这个位置在 U 盘/移动盘/网络盘上。这类盘没有回收站，本程序不提供直接删除——宁可删不掉，也不会真的毁掉东西。");
            return 0;
        }
        wchar_t probe[64];
        wcscpy(probe, L"\\\\?\\");
        wcscat(probe, root);
        wcscat(probe, L"$Recycle.Bin");
        if (GetFileAttributesW(probe) == INVALID_FILE_ATTRIBUTES) {
            set_msg(why, whyn, "这块盘的回收站被关掉了（找不到 $Recycle.Bin）。可以手动删除，或在系统设置里恢复该盘的回收站后重试。");
            return 0;
        }
        return 1;
    }
    set_msg(why, whyn, "这个位置不是普通本地磁盘路径（网络位置没有回收站），本程序不提供直接删除。");
    return 0;
}

/* shell 返回码 + 系统错误码 → 人话 */
static void explain_shell(DWORD rc, DWORD lasterr, char *msg, size_t n)
{
    switch (rc) {
        case 0x71: set_msg(msg, n, "源和目标指向同一个文件，无需处理。"); return;
        case 0x74: set_msg(msg, n, "不能把整个盘符移进回收站，请挑盘里的具体文件夹。"); return;
        case 0x78: case 0x10078:
            set_msg(msg, n, "被拒绝访问：多半是它正被别的程序占用（浏览器、编辑器、杀毒软件正在扫描），或需要管理员权限。关掉相关程序再试通常就好了。");
            return;
        case 0x79: set_msg(msg, n, "路径太深，系统接口处理不了。可以在「打开位置」里手动整理最深的那几层。"); return;
        case 0x7C: set_msg(msg, n, "系统认为这个路径无效（可能含不允许的字符，或它刚被移动过）。"); return;
        case 0x80: case 0x81: set_msg(msg, n, "名字太长，系统接口处理不了。可以在「打开位置」里手动把它移进回收站。"); return;
        case 0x82: case 0x83: case 0x84: set_msg(msg, n, "目标是光驱/只读介质，无法删除。"); return;
        case 0x85: set_msg(msg, n, "文件太大，回收站装不下。"); return;
        case 0x87: set_msg(msg, n, "介质写保护，无法删除。"); return;
        case 0x75: set_msg(msg, n, "操作被取消。"); return;
        default: break;
    }
    if (lasterr == ERROR_SHARING_VIOLATION || lasterr == ERROR_LOCK_VIOLATION ||
        rc == ERROR_SHARING_VIOLATION || rc == ERROR_LOCK_VIOLATION)
        set_msg(msg, n, "它正被别的程序占用，等那个程序关掉再删最稳。");
    else if (lasterr == ERROR_ACCESS_DENIED)
        set_msg(msg, n, "访问被拒绝：可能需要管理员权限，或它正被占用。");
    else if (lasterr == ERROR_PATH_NOT_FOUND || lasterr == ERROR_FILE_NOT_FOUND)
        set_msg(msg, n, "系统找不到这个路径了（可能刚被移动或删除）。");
    else {
        char t[180];
        snprintf(t, sizeof t, "系统接口没能完成删除（错误码 0x%lX）。", (unsigned long)rc);
        set_msg(msg, n, t);
    }
}

/* 干一次 SHFileOperationW。成功返回 1 */
static int shell_recycle(const wchar_t *full, DWORD *rc_out, DWORD *lasterr_out)
{
    size_t l = wcslen(full);
    if (l == 0 || l > 32000) return 0;
    wchar_t *from = (wchar_t *)calloc(l + 2, sizeof(wchar_t)); /* 双 NUL 结尾是 shell 的硬要求 */
    if (!from) return 0;
    wcscpy(from, full);
    SHFILEOPSTRUCTW op;
    memset(&op, 0, sizeof op);
    op.wFunc = FO_DELETE;
    op.pFrom = from;
    op.fFlags = FOF_ALLOWUNDO | FOF_SILENT | FOF_NOCONFIRMATION | FOF_NOERRORUI | FOF_NOCONFIRMMKDIR;
    SetLastError(0);
    int r = SHFileOperationW(&op);
    DWORD le = GetLastError();
    int aborted = op.fAnyOperationsAborted;
    free(from);
    if (rc_out) *rc_out = (DWORD)r;
    if (lasterr_out) *lasterr_out = le;
    return r == 0 && !aborted;
}

int ds_trash_ex(const char *path_utf8, char *msg, size_t msgsz)
{
    com_init();
    set_msg(msg, msgsz, "");
    if (!path_utf8 || !path_utf8[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }

    wchar_t *full = normalize(path_utf8);
    if (!full) { set_msg(msg, msgsz, "路径写法不合法（含非法字符或无法解析）。"); return DS_TRASH_BADPATH; }

    size_t fl = wcslen(full);
    if (fl < 4 || (fl == 3 && full[1] == L':')) {   /* 盘根本身："删掉整个 D 盘"不该由清理工具做 */
        free(full);
        set_msg(msg, msgsz, "不能把整个盘符移进回收站，请挑盘里的具体文件夹或文件。");
        return DS_TRASH_BADPATH;
    }
    if (full[0] == L'\\' && full[1] == L'\\') {
        free(full);
        set_msg(msg, msgsz, "网络位置的路径不支持移进回收站。");
        return DS_TRASH_NORECYCLE;
    }

    DWORD attrs = attrs_ext(full);   /* \\?\ 前缀：260 字符以上的路径也不会假报"找不到" */
    if (attrs == INVALID_FILE_ATTRIBUTES) {
        free(full);
        set_msg(msg, msgsz, "它已经不在了（可能刚被删过，或已被移走）。");
        return DS_TRASH_GONE;        /* 对用户是"这条不用再删了"，不是错误 */
    }

    char why[300];
    why[0] = 0;
    if (!volume_recyclable(full, why, sizeof why)) {
        free(full);
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }

    if (fl >= 260) {                 /* shell 回收站接口吃不下长路径，提前说清楚 */
        free(full);
        set_msg(msg, msgsz, "路径太长（超过 260 字符），Windows 回收站接口处理不了。可以在「打开位置」里手动把最深的几层分批移进回收站。");
        return DS_TRASH_TOOLONG;
    }

    DWORD rc = 0, le = 0;
    if (shell_recycle(full, &rc, &le) && attrs_ext(full) == INVALID_FILE_ATTRIBUTES) {
        free(full);
        return DS_TRASH_OK;
    }

    /* 只读是删不掉的头号原因，清掉再来一次；但预算给得很紧（4000 项 / 1.2 秒），
     * 超过就带着现状往下走——宁可这次少救一点，也不能让页面卡成"点了没反应"。 */
    long budget = 4000;
    clear_readonly_walk(full, 0, &budget, GetTickCount64() + 1200);
    Sleep(250);                      /* 瞬时占用（刚关掉的句柄、杀软扫描）等一拍往往就放开 */
    DWORD rc2 = 0, le2 = 0;
    int reported_ok = shell_recycle(full, &rc2, &le2);
    /* 关键复核：FOF_NOERRORUI 下 shell 可能"报成功却留了尾巴"（里面有文件被占用时只删掉一部分）。
     * 不复核就会变成"页面说删好了、重扫它还在"——最伤信任的一种表现，所以宁可多说一句。 */
    if (attrs_ext(full) == INVALID_FILE_ATTRIBUTES) { free(full); return DS_TRASH_OK; }
    if (reported_ok) {
        free(full);
        set_msg(msg, msgsz, "只删掉了一部分：这个文件夹里有文件正被别的程序占用。关掉相关程序（浏览器 / 编辑器）后再点一次即可。");
        return DS_TRASH_PARTIAL;
    }
    rc = rc2;
    le = le2;

    char detail[300] = "";
    explain_shell(rc, le, detail, sizeof detail);
    int code;
    if (le == ERROR_SHARING_VIOLATION || le == ERROR_LOCK_VIOLATION || le == ERROR_ACCESS_DENIED ||
        /* 实测：被独占锁住时 SHFileOperationW 会直接回 Win32 错误码 0x20（共享冲突），
         * 而不是文档里那套 DE_* 码——两条路都要认，否则会退化成含糊的"没能删除"。 */
        rc == ERROR_SHARING_VIOLATION || rc == ERROR_LOCK_VIOLATION ||
        rc == 0x78 || rc == 0x10078)
        code = DS_TRASH_BUSY;
    else if (rc == 0x80 || rc == 0x81 || rc == 0x79) code = DS_TRASH_TOOLONG;
    else if (rc == 0x74 || rc == 0x7C) code = DS_TRASH_BADPATH;
    else code = DS_TRASH_FAIL;
    set_msg(msg, msgsz, detail);
    free(full);
    return code;
}

int ds_trash_path(const char *path_utf8)
{
    return ds_trash_ex(path_utf8, NULL, 0);
}

/* ---------- 只清"没被占用"的文件 ----------
 * 场景：C:\Users\x\AppData\Local\Temp 这种目录，整体删永远失败（总有几个文件被占着）。
 * 做法：递归扫一遍，挑出最大的 IDLE_MAX_FILES 个文件，从大到小逐个试着移进回收站；
 *       谁的删除失败（被占用）就跳过谁，不影响其余文件。全程仍然只进回收站。 */
#define IDLE_MAX_FILES 400      /* 单次最多处理多少个文件 */
#define IDLE_MAX_SCAN 40000     /* 扫描上限，防超大目录把时间耗光 */
#define IDLE_BUDGET_MS 9000     /* 墙钟预算：到点就收手，把结果如实报回去 */

typedef struct { char *path; uint64_t size; } IdleEnt;
typedef struct { IdleEnt *v; int n, cap; long scanned; } IdleList;

static void idle_push(IdleList *l, const wchar_t *full, uint64_t size)
{
    if (l->n >= IDLE_MAX_FILES && size <= l->v[l->n - 1].size) return; /* 满了且比最小的小 → 丢 */
    char *u = fs_utf16_to_utf8(full);
    if (!u) return;
    if (l->n == l->cap) {
        int nc = l->cap ? l->cap * 2 : 64;
        IdleEnt *nv = (IdleEnt *)realloc(l->v, (size_t)nc * sizeof(IdleEnt));
        if (!nv) { free(u); return; }
        l->v = nv; l->cap = nc;
    }
    l->v[l->n].path = u;
    l->v[l->n].size = size;
    l->n++;
}

static int idle_cmp(const void *a, const void *b)
{
    const IdleEnt *x = (const IdleEnt *)a, *y = (const IdleEnt *)b;
    if (x->size != y->size) return x->size > y->size ? -1 : 1;
    return strcmp(x->path, y->path);
}

/* 递归收集文件（不收集目录；目录先留着，免得把还在用的东西一起端了） */
static void idle_walk(const wchar_t *dir, IdleList *l, int depth, uint64_t deadline)
{
    if (depth > 32 || l->scanned >= IDLE_MAX_SCAN || GetTickCount64() > deadline) return;
    size_t pl = wcslen(dir) + 3;
    wchar_t *pat = (wchar_t *)malloc(pl * sizeof(wchar_t));
    if (!pat) return;
    wcscpy(pat, dir);
    wcscat(pat, L"\\*");
    wchar_t *pe = extended(pat);
    free(pat);
    if (!pe) return;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pe, &fd);
    free(pe);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue; /* 联接不追，防绕圈 */
        size_t need = wcslen(dir) + wcslen(fd.cFileName) + 2;
        wchar_t *child = (wchar_t *)malloc(need * sizeof(wchar_t));
        if (!child) break;
        wcscpy(child, dir);
        wcscat(child, L"\\");
        wcscat(child, fd.cFileName);
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            idle_walk(child, l, depth + 1, deadline);
        } else {
            l->scanned++;
            idle_push(l, child, ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow);
        }
        free(child);
        if (GetTickCount64() > deadline) break;
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

int ds_trash_idle(const char *dir_utf8, uint64_t *moved, uint64_t *bytes,
                  uint64_t *skipped, char *msg, size_t msgsz)
{
    com_init();
    if (moved) *moved = 0;
    if (bytes) *bytes = 0;
    if (skipped) *skipped = 0;
    set_msg(msg, msgsz, "");
    IdleList l;
    memset(&l, 0, sizeof l);
    wchar_t *full = normalize(dir_utf8);
    if (!full) { set_msg(msg, msgsz, "路径不合法。"); return DS_TRASH_BADPATH; }
    if (attrs_ext(full) == INVALID_FILE_ATTRIBUTES) {
        free(full);
        set_msg(msg, msgsz, "它已经不在了。");
        return DS_TRASH_GONE;
    }
    char why[300]; why[0] = 0;
    if (!volume_recyclable(full, why, sizeof why)) {
        free(full);
        set_msg(msg, msgsz, why);
        return DS_TRASH_NORECYCLE;
    }
    uint64_t deadline = GetTickCount64() + IDLE_BUDGET_MS;
    idle_walk(full, &l, 0, deadline);
    free(full);

    if (l.n > 1) qsort(l.v, (size_t)l.n, sizeof(IdleEnt), idle_cmp);
    int take = l.n < IDLE_MAX_FILES ? l.n : IDLE_MAX_FILES;
    uint64_t mv = 0, by = 0, sk = 0;
    for (int i = 0; i < take; i++) {
        if (GetTickCount64() > deadline) { sk += (uint64_t)(take - i); break; }
        wchar_t *w = fs_utf8_to_utf16(l.v[i].path, -1);
        if (!w) { sk++; continue; }
        wchar_t *e = extended(w);
        if (e) {
            DWORD a = GetFileAttributesW(e);
            if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
                SetFileAttributesW(e, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
            free(e);
        }
        DWORD rc = 0, le = 0;
        int ok = shell_recycle(w, &rc, &le);
        if (ok) {
            DWORD a2 = 0;
            wchar_t *e2 = extended(w);
            if (e2) { a2 = GetFileAttributesW(e2); free(e2); }
            ok = (a2 == INVALID_FILE_ATTRIBUTES);
        }
        free(w);
        if (ok) { mv++; by += l.v[i].size; }
        else sk++;
    }
    for (int i = 0; i < l.n; i++) free(l.v[i].path);
    free(l.v);
    if (moved) *moved = mv;
    if (bytes) *bytes = by;
    if (skipped) *skipped = sk;
    if (mv == 0) {
        set_msg(msg, msgsz, "里面每个文件都正被程序占用着，一个都没能挪走。等那些程序关掉后再试。");
        return DS_TRASH_BUSY;
    }
    return DS_TRASH_OK;
}

/* ---------- 到底是谁占着它？（Windows Restart Manager，只查不杀） ----------
 * 目标：把"文件被别的程序占用"升级成"是 Chrome 占着它"——用户才知道该关哪个。
 * 为什么运行时加载 DLL 而不是链接：MinGW 没带 RstrtMgr 的导入库（链接器会找不到），
 * 而且这样链接参数一个字都不用改；万一系统缺这个 DLL，就静默退化成原来那句话。 */
typedef DWORD (WINAPI *fn_RmStartSession)(DWORD *, DWORD, WCHAR *);
typedef DWORD (WINAPI *fn_RmRegisterResources)(DWORD, UINT, LPCWSTR *, UINT, const RM_UNIQUE_PROCESS *, UINT, LPCWSTR *);
typedef DWORD (WINAPI *fn_RmGetList)(DWORD, UINT *, UINT *, RM_PROCESS_INFO *, LPDWORD);
typedef DWORD (WINAPI *fn_RmEndSession)(DWORD);

static int rm_load(fn_RmStartSession *p1, fn_RmRegisterResources *p2, fn_RmGetList *p3, fn_RmEndSession *p4)
{
    static int tried = 0;
    static fn_RmStartSession a; static fn_RmRegisterResources b;
    static fn_RmGetList c; static fn_RmEndSession d;
    if (!tried) {
        tried = 1;
        HMODULE mod = LoadLibraryW(L"RstrtMgr.dll");
        if (mod) {
            /* 先经 void* 一转：直接 FARPROC→函数指针会被 -Wcast-function-type 报类型不兼容 */
            a = (fn_RmStartSession)(void *)GetProcAddress(mod, "RmStartSession");
            b = (fn_RmRegisterResources)(void *)GetProcAddress(mod, "RmRegisterResources");
            c = (fn_RmGetList)(void *)GetProcAddress(mod, "RmGetList");
            d = (fn_RmEndSession)(void *)GetProcAddress(mod, "RmEndSession");
            if (!a || !b || !c || !d) { a = NULL; b = NULL; c = NULL; d = NULL; }
        }
    }
    if (!a || !b || !c || !d) return 0;
    *p1 = a; *p2 = b; *p3 = c; *p4 = d;
    return 1;
}

static int holder_dup(const char *out, const char *nm)
{
    size_t l = strlen(nm);
    for (const char *p = out; *p; ) {
        const char *nl = strchr(p, '\n');
        size_t seg = nl ? (size_t)(nl - p) : strlen(p);
        if (seg == l && _strnicmp(p, nm, seg) == 0) return 1;
        if (!nl) break;
        p = nl + 1;
    }
    return 0;
}

int ds_trash_holders(const char *path_utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    if (!path_utf8 || !path_utf8[0] || !out || outsz < 4) return 0;
    fn_RmStartSession f1; fn_RmRegisterResources f2; fn_RmGetList f3; fn_RmEndSession f4;
    if (!rm_load(&f1, &f2, &f3, &f4)) return 0;
    wchar_t *wpath = fs_utf8_to_utf16(path_utf8, -1);
    if (!wpath) return 0;
    DWORD sess = 0;
    WCHAR key[CCH_RM_SESSION_KEY + 1];
    memset(key, 0, sizeof key);
    if (f1(&sess, 0, key) != ERROR_SUCCESS) { free(wpath); return 0; }
    LPCWSTR files[1] = { wpath };
    int n = 0;
    if (f2(sess, 1, files, 0, NULL, 0, NULL) == ERROR_SUCCESS) {
        UINT need = 0, got = 0;
        DWORD reasons = 0;
        DWORD rc = f3(sess, &need, &got, NULL, &reasons);   /* 先问要多大缓冲 */
        if (rc == ERROR_MORE_DATA && need > 0 && need <= 1024) {
            RM_PROCESS_INFO *infos = (RM_PROCESS_INFO *)calloc(need, sizeof(RM_PROCESS_INFO));
            if (infos) {
                got = need;
                if (f3(sess, &need, &got, infos, &reasons) == ERROR_SUCCESS) {
                    size_t used = 0;
                    for (UINT i = 0; i < got && n < 3; i++) {
                        char *nm = fs_utf16_to_utf8(infos[i].strAppName);
                        if (!nm) continue;
                        /* 带上 PID：像 "Python" 这种通用宿主名，用户得靠 PID 在任务管理器里认出它 */
                        char label[128];
                        if (nm[0]) snprintf(label, sizeof label, "%s（PID %lu）", nm, (unsigned long)infos[i].Process.dwProcessId);
                        else snprintf(label, sizeof label, "PID %lu", (unsigned long)infos[i].Process.dwProcessId);
                        if (!holder_dup(out, label)) {
                            size_t l = strlen(label);
                            if (used + l + 2 <= outsz) {
                                if (used) out[used++] = '\n';
                                memcpy(out + used, label, l);
                                used += l;
                                out[used] = 0;
                                n++;
                            }
                        }
                        free(nm);
                    }
                }
                free(infos);
            }
        }
    }
    f4(sess);
    free(wpath);
    return n;
}

const char *ds_trash_code_name(int code)
{
    switch (code) {
        case DS_TRASH_OK: return "ok";
        case DS_TRASH_GONE: return "gone";
        case DS_TRASH_BADPATH: return "badpath";
        case DS_TRASH_TOOLONG: return "toolong";
        case DS_TRASH_BUSY: return "busy";
        case DS_TRASH_NORECYCLE: return "norecycle";
        case DS_TRASH_PARTIAL: return "partial";
        default: return "fail";
    }
}
