/* Windows 回收站后端：把"移进回收站"这件事落到 shell 的 FO_DELETE + FOF_ALLOWUNDO。
 *
 * 三平台共用流水线在 trash.c；这里只提供三个平台动作：
 *   plat_recycle           —— 真的移进回收站（一次 SHFileOperationW）
 *   plat_recycle_classify  —— shell 错误码 → 六类诊断（人话）
 *   plat_file_holders      —— Restart Manager 查"谁占着它"（只查不杀）
 */
#include "plat.h"

#if DS_OS_WINDOWS

#include "fsutil.h"
#include "trash.h"
#include <windows.h>
#include <shellapi.h>
#include <objbase.h>
#include <restartmanager.h>   /* 只为了 RM_PROCESS_INFO 等类型定义；函数是运行时从 DLL 里取的 */
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

int plat_recycle_path_limit(void) { return 260; }   /* shell 回收站接口的老限制 */

/* COM 是"按线程"初始化的：删除跑在后台工作线程上，用一个全局标志会让第二个线程
 * 误以为已经初始化过。每次都调一遍最省心（同线程重复调用只会返回 S_FALSE）。 */
static void com_init(void)
{
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
}

int plat_recycle(const char *abs_utf8, unsigned long *rc_out, unsigned long *lasterr_out,
                 int *aborted_out)
{
    if (rc_out) *rc_out = 0;
    if (lasterr_out) *lasterr_out = 0;
    if (aborted_out) *aborted_out = 0;
    com_init();
    wchar_t *w = fs_utf8_to_utf16(abs_utf8, -1);
    if (!w) return 0;
    size_t l = wcslen(w);
    if (l == 0 || l > 32000) { free(w); return 0; }
    wchar_t *from = (wchar_t *)calloc(l + 2, sizeof(wchar_t)); /* 双 NUL 结尾是 shell 的硬要求 */
    if (!from) { free(w); return 0; }
    wcscpy(from, w);
    free(w);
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
    if (rc_out) *rc_out = (unsigned long)r;
    if (lasterr_out) *lasterr_out = (unsigned long)le;
    if (aborted_out) *aborted_out = aborted;
    return (r == 0 && !aborted) ? 1 : 0;
}

/* shell 返回码 + 系统错误码 → 人话 */
int plat_recycle_classify(unsigned long rc, unsigned long lasterr, char *msg, size_t n)
{
    const char *text = NULL;
    switch (rc) {
        case 0x71: text = "源和目标指向同一个文件，无需处理。"; break;
        case 0x74: text = "不能把整个盘符移进回收站，请挑盘里的具体文件夹。"; break;
        case 0x78: case 0x10078:
            text = "被拒绝访问：多半是它正被别的程序占用（浏览器、编辑器、杀毒软件正在扫描），或需要管理员权限。关掉相关程序再试通常就好了。";
            break;
        case 0x79: text = "路径太深，系统接口处理不了。可以在「打开位置」里手动整理最深的那几层。"; break;
        case 0x7C: text = "系统认为这个路径无效（可能含不允许的字符，或它刚被移动过）。"; break;
        case 0x80: case 0x81: text = "名字太长，系统接口处理不了。可以在「打开位置」里手动把它移进回收站。"; break;
        case 0x82: case 0x83: case 0x84: text = "目标是光驱/只读介质，无法删除。"; break;
        case 0x85: text = "文件太大，回收站装不下。"; break;
        case 0x87: text = "介质写保护，无法删除。"; break;
        case 0x75: text = "操作被取消。"; break;
        default: break;
    }
    if (!text) {
        if (lasterr == ERROR_SHARING_VIOLATION || lasterr == ERROR_LOCK_VIOLATION ||
            rc == ERROR_SHARING_VIOLATION || rc == ERROR_LOCK_VIOLATION)
            text = "它正被别的程序占用，等那个程序关掉再删最稳。";
        else if (lasterr == ERROR_ACCESS_DENIED)
            text = "访问被拒绝：可能需要管理员权限，或它正被占用。";
        else if (lasterr == ERROR_PATH_NOT_FOUND || lasterr == ERROR_FILE_NOT_FOUND)
            text = "系统找不到这个路径了（可能刚被移动或删除）。";
    }
    if (msg && n) {
        if (text) snprintf(msg, n, "%s", text);
        else snprintf(msg, n, "系统接口没能完成删除（错误码 0x%lX）。", rc);
    }
    if (lasterr == ERROR_SHARING_VIOLATION || lasterr == ERROR_LOCK_VIOLATION || lasterr == ERROR_ACCESS_DENIED ||
        /* 实测：被独占锁住时 SHFileOperationW 会直接回 Win32 错误码 0x20（共享冲突），
         * 而不是文档里那套 DE_* 码——两条路都要认，否则会退化成含糊的"没能删除"。 */
        rc == ERROR_SHARING_VIOLATION || rc == ERROR_LOCK_VIOLATION ||
        rc == 0x78 || rc == 0x10078)
        return DS_TRASH_BUSY;
    if (rc == 0x80 || rc == 0x81 || rc == 0x79) return DS_TRASH_TOOLONG;
    if (rc == 0x74 || rc == 0x7C) return DS_TRASH_BADPATH;
    return DS_TRASH_FAIL;
}

int plat_recycle_bin_info(uint64_t *items, uint64_t *bytes)
{
    if (items) *items = 0;
    if (bytes) *bytes = 0;
    SHQUERYRBINFO qi;
    memset(&qi, 0, sizeof qi);
    qi.cbSize = sizeof qi;
    /* NULL = 汇总所有盘的回收站 */
    if (SHQueryRecycleBinW(NULL, &qi) != S_OK) return 0;
    if (items) *items = (uint64_t)qi.i64NumItems;
    if (bytes) *bytes = (uint64_t)qi.i64Size;
    return 1;
}

/* 该从扫描里跳过的回收站：每个盘根底下的 $Recycle.Bin。
 * 分隔符保持反斜杠：/api/plan 的输出是给人看的 Windows 风格路径（扫描层两种都认）。 */
int plat_trash_exclude_dirs(const char *root_abs, char ***out, int *n)
{
    if (!out || !n || !root_abs) return -1;
    static const char tail[] = "$Recycle.Bin\\";
    size_t rl = strlen(root_abs);
    int need_sep = (rl > 0 && root_abs[rl - 1] != '/' && root_abs[rl - 1] != '\\');
    char *ex = (char *)malloc(rl + (size_t)need_sep + sizeof tail);
    if (!ex) return -1;
    memcpy(ex, root_abs, rl);
    size_t at = rl;
    if (need_sep) ex[at++] = '\\';
    memcpy(ex + at, tail, sizeof tail);
    char **arr = (char **)malloc(sizeof(char *));
    if (!arr) { free(ex); return -1; }
    arr[0] = ex;
    *out = arr;
    *n = 1;
    return 0;
}

/* ---------- 到底是谁占着它？（Restart Manager，只查不杀） ----------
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

int plat_file_holders(const char *abs_utf8, char *out, size_t outsz)
{
    if (out && outsz) out[0] = 0;
    if (!abs_utf8 || !out || outsz < 4) return 0;
    fn_RmStartSession f1; fn_RmRegisterResources f2; fn_RmGetList f3; fn_RmEndSession f4;
    if (!rm_load(&f1, &f2, &f3, &f4)) return 0;
    wchar_t *wpath = fs_utf8_to_utf16(abs_utf8, -1);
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

#endif /* DS_OS_WINDOWS */
