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
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static int com_ready = 0;

static void com_init(void)
{
    if (!com_ready) {
        CoInitializeEx(NULL, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        com_ready = 1;
    }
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
 * 带条数预算：撞上限就收手，不跟一棵巨型目录死磕。 */
static void clear_readonly_walk(const wchar_t *full, int depth, long *budget)
{
    if (depth > 64 || *budget <= 0) return;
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
        clear_readonly_walk(child, depth + 1, budget);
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
    if (lasterr == ERROR_SHARING_VIOLATION || lasterr == ERROR_LOCK_VIOLATION)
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

    long budget = 200000;            /* 只读是删不掉的头号原因：递归清掉再来一次 */
    clear_readonly_walk(full, 0, &budget);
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
