/* 永久删除（不进回收站、不可恢复）。
 *
 * 这是全工程**唯一**一处物理删除，按用户要求给"绿灯项"开放。
 * 正因为它是唯一一处，闸门全部做死在服务端，不靠前端藏按钮：
 *   ① 只允许对规则判定为**绿灯**的路径动手（判定在 webserver 里做，见 tier_of_path）；
 *   ② 盘根 / 扫描范围之外 / 回收站内部 一律拒绝；
 *   ③ 界面上它是次级红色按钮，写着"不可恢复"，并且还要再点一次确认。
 *
 * 实现上就是"自己递归删"：先清只读属性再删，删目录要等子项都删完再 RemoveDirectoryW。
 */
#define WIN32_LEAN_AND_MEAN 1
#include "purge.h"
#include "fsutil.h"
#include <windows.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>

static void set_msg(char *msg, size_t n, const char *text)
{
    if (msg && n) snprintf(msg, n, "%s", text);
}

/* 加 \\?\ 前缀：DeleteFile / RemoveDirectory 对 260 字符以上的路径也要靠它 */
static wchar_t *ext(const wchar_t *full)
{
    size_t l = wcslen(full);
    if (l >= 4 && full[0] == L'\\' && full[1] == L'\\' && full[2] == L'?' && full[3] == L'\\') {
        wchar_t *c = (wchar_t *)malloc((l + 1) * sizeof(wchar_t));
        if (c) memcpy(c, full, (l + 1) * sizeof(wchar_t));
        return c;
    }
    wchar_t *o = (wchar_t *)malloc((l + 5) * sizeof(wchar_t));
    if (!o) return NULL;
    o[0] = L'\\'; o[1] = L'\\'; o[2] = L'?'; o[3] = L'\\';
    memcpy(o + 4, full, (l + 1) * sizeof(wchar_t));
    return o;
}

/* 递归删。返回 1=这棵子树已经彻底没了；0=有东西没删掉（多半被占用） */
static int purge_walk(const wchar_t *full, uint64_t *files, uint64_t *bytes, int depth)
{
    if (depth > 96) return 0;
    wchar_t *e = ext(full);
    if (!e) return 0;
    DWORD a = GetFileAttributesW(e);
    if (a == INVALID_FILE_ATTRIBUTES) { free(e); return 1; }   /* 已经不在了，也算干净 */
    if (a & FILE_ATTRIBUTE_READONLY) {
        SetFileAttributesW(e, a & ~(DWORD)FILE_ATTRIBUTE_READONLY);
        a &= ~(DWORD)FILE_ATTRIBUTE_READONLY;
    }
    if (!(a & FILE_ATTRIBUTE_DIRECTORY)) {
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(e, &fd);      /* 取大小只为了统计，取不到就按 0 算 */
        uint64_t sz = (h != INVALID_HANDLE_VALUE) ? (((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow) : 0;
        if (h != INVALID_HANDLE_VALUE) FindClose(h);
        int ok = DeleteFileW(e) ? 1 : 0;
        free(e);
        if (ok) { if (files) (*files)++; if (bytes) *bytes += sz; }
        return ok;
    }
    size_t pl = wcslen(e) + 3;
    wchar_t *pat = (wchar_t *)malloc(pl * sizeof(wchar_t));
    if (!pat) { free(e); return 0; }
    wcscpy(pat, e);
    wcscat(pat, L"\\*");
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    free(pat);
    int ok = 1;
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (!wcscmp(fd.cFileName, L".") || !wcscmp(fd.cFileName, L"..")) continue;
            size_t need = wcslen(full) + wcslen(fd.cFileName) + 2;
            wchar_t *child = (wchar_t *)malloc(need * sizeof(wchar_t));
            if (!child) { ok = 0; continue; }
            wcscpy(child, full);
            wcscat(child, L"\\");
            wcscat(child, fd.cFileName);
            ok &= purge_walk(child, files, bytes, depth + 1);
            free(child);
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    if (ok) ok = RemoveDirectoryW(e) ? 1 : 0;
    free(e);
    return ok;
}

int ds_purge_ex(const char *path_utf8, uint64_t *files, uint64_t *bytes, char *msg, size_t msgsz)
{
    if (files) *files = 0;
    if (bytes) *bytes = 0;
    set_msg(msg, msgsz, "");
    if (!path_utf8 || !path_utf8[0]) { set_msg(msg, msgsz, "没给路径。"); return DS_TRASH_BADPATH; }
    wchar_t *w = fs_utf8_to_utf16(path_utf8, -1);
    if (!w) { set_msg(msg, msgsz, "路径写法不合法。"); return DS_TRASH_BADPATH; }
    size_t wl = wcslen(w);
    for (size_t i = 0; i < wl; i++) if (w[i] == L'/') w[i] = L'\\';
    while (wl > 3 && w[wl - 1] == L'\\') w[--wl] = 0;
    DWORD need = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *full = need ? (wchar_t *)malloc(((size_t)need + 2) * sizeof(wchar_t)) : NULL;
    if (!full || !GetFullPathNameW(w, need + 2, full, NULL)) {
        free(full); free(w);
        set_msg(msg, msgsz, "路径解析失败。");
        return DS_TRASH_BADPATH;
    }
    free(w);
    size_t fl = wcslen(full);
    if (fl < 4 || (fl == 3 && full[1] == L':')) {   /* 盘根：永久删除更不许碰 */
        free(full);
        set_msg(msg, msgsz, "不能永久删除整个盘符。");
        return DS_TRASH_BADPATH;
    }

    uint64_t f = 0, b = 0;
    int ok = purge_walk(full, &f, &b, 0);
    free(full);
    if (files) *files = f;
    if (bytes) *bytes = b;
    if (ok) return DS_TRASH_OK;
    if (f == 0) {
        set_msg(msg, msgsz, "一个都没删掉：里面的东西正被程序占用着。关掉相关程序后再试。");
        return DS_TRASH_BUSY;
    }
    char t[220];
    snprintf(t, sizeof t, "删掉了 %llu 个文件（约 %llu MB），但有一部分正被程序占用、没能删掉。",
             (unsigned long long)f, (unsigned long long)(b / 1048576));
    set_msg(msg, msgsz, t);
    return DS_TRASH_PARTIAL;
}

int purge_housekeeping_delete(const char *path_utf8)
{
    if (!path_utf8 || !path_utf8[0]) return 1;
    wchar_t *w = fs_utf8_to_utf16(path_utf8, -1);
    if (!w) return 0;
    if (GetFileAttributesW(w) == INVALID_FILE_ATTRIBUTES) { free(w); return 1; }  /* 本来就不在 */
    int ok = DeleteFileW(w) ? 1 : 0;
    free(w);
    return ok;
}
