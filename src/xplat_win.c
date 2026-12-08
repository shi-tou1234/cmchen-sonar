/* xplat_win —— xplat 的 Windows 实现（MinGW-w64 / Win10+）。
 * 这是全工程唯一碰 winsock、BCrypt、ShellExecute 的可移植层文件
 * （appwin.c/pickdir.c/trash.c 是整个功能即 Windows 专属的另外三块，不走本层）。 */
#define WIN32_LEAN_AND_MEAN 1
#include "xplat.h"
#include "fsutil.h"
#include <windows.h>
#include <winioctl.h>   /* IOCTL_STORAGE_QUERY_PROPERTY：盘型探测（寻道惩罚位） */
#include <shellapi.h>
#include <bcrypt.h>
#include <stdlib.h>
#include <string.h>

/* 定长互斥量的容量断言：哪天平台头把结构撑大过 128 字节，这里直接编译红 */
typedef char xmutex_size_check[(sizeof(XMutex) >= sizeof(CRITICAL_SECTION)) ? 1 : -1];

/* ---------- 路径与文件 ---------- */

char *xpath_abs(const char *u8)
{
    if (!u8) return NULL;
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    if (!w) return NULL;
    size_t need = GetFullPathNameW(w, 0, NULL, NULL);
    wchar_t *wa = (wchar_t *)malloc((need + 2) * sizeof(wchar_t));
    char *out = NULL;
    if (wa && GetFullPathNameW(w, (DWORD)need + 2, wa, NULL)) out = fs_utf16_to_utf8(wa);
    free(wa); free(w);
    return out;
}

FILE *xfile_fopen(const char *u8, const char *mode)
{
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    wchar_t wm[16];
    if (!w) return NULL;
    int i = 0;
    for (; mode && mode[i] && i < 15; i++) wm[i] = (wchar_t)mode[i];
    wm[i] = 0;
    FILE *f = _wfopen(w, wm);
    free(w);
    return f;
}

char *xpath_self_dir(void)
{
    wchar_t exe[MAX_PATH + 2];
    DWORD n = GetModuleFileNameW(NULL, exe, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return NULL;
    wchar_t *bs = wcsrchr(exe, L'\\');
    if (bs) *bs = 0;
    return fs_utf16_to_utf8(exe);
}

/* ---------- 目录枚举 ---------- */

/* FileIdBothDirectoryInfo 批量枚举：一次系统调用取一批条目，且每条自带 64 位文件
 * 索引（NTFS=MFT 记录号，FAT/exFAT 也有等价物）——去重第一幕的硬链接预剔全靠它。
 * Vista 起就有；卷/目录打不开或类不被支持时退回 FindFirstFileExW 老路（fid 全 0）。 */
enum { XDIR_FIRST_BATCH = 8192, XDIR_BATCH = 65536 };

struct XDir {
    HANDLE h;
    WIN32_FIND_DATAW fd;      /* 兜底路线用 */
    unsigned char fid_enum;   /* 1=FileIdBothDirectoryInfo 批量枚举 */
    unsigned char *buf;       /* 批量缓冲 */
    DWORD bufcap, buflen, bufpos;  /* 缓冲容量、有效量和已消费量 */
    int has_pending;          /* 兜底路线：FindFirst 的首个结果还在 fd 里 */
    char name[1024];          /* 当前条目的 UTF-8 名（out->name 指向它） */
};

int xvol_serial(const char *root_u8, uint64_t *serial)
{
    /* 只取盘符根（"X:\"）查询：GetVolumeInformationW 对 \\?\X:\ 卷根接受、对
     * \\?\X:\子目录\ 不认——而扫描根多为子目录。盘符根是纯 ASCII，不需要扩长前缀。 */
    if (!root_u8 || !(root_u8[0] && root_u8[1] == ':')) return 0;
    wchar_t root[4] = L"A:\\";
    root[0] = (wchar_t)root_u8[0];
    DWORD serno = 0;
    if (!GetVolumeInformationW(root, NULL, 0, &serno, NULL, NULL, NULL, 0)) return 0;
    if (serial) *serial = serno;
    return 1;
}

int xvol_seek_penalty(const char *root_u8)
{
    /* 问存储设备"随机读要不要付寻道钱"：机械盘 1，SSD 0，探测不了 -1。
     * 路径 "C:\" → 设备名 "\\.\C:"（注意不是 \\?\ 扩长前缀，这是 DOS 设备命名空间）。
     * 0 访问权就够发这个查询 IOCTL（文档口径），不需要管理员。 */
    if (!root_u8 || !root_u8[0]) return -1;
    wchar_t dev[8] = L"\\\\.\\:";
    size_t n = strlen(root_u8);
    if (!(n >= 2 && root_u8[1] == ':')) return -1;   /* 只认 "X:\" 形态的卷根 */
    dev[4] = (wchar_t)root_u8[0];
    HANDLE h = CreateFileW(dev, 0, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                           OPEN_EXISTING, 0, NULL);
    if (h == INVALID_HANDLE_VALUE) return -1;
    typedef struct {
        ULONG Version;
        ULONG Size;
        BOOLEAN IncursSeekPenalty;
    } DS_SEEK_PENALTY_DESC;   /* 老版 MinGW 的 winioctl.h 缺这个描述符，自带一份 */
    STORAGE_PROPERTY_QUERY q;
    memset(&q, 0, sizeof q);
    q.PropertyId = StorageDeviceSeekPenaltyProperty;
    q.QueryType = PropertyStandardQuery;
    DS_SEEK_PENALTY_DESC dsc;
    memset(&dsc, 0, sizeof dsc);
    DWORD got = 0;
    int ok = DeviceIoControl(h, IOCTL_STORAGE_QUERY_PROPERTY, &q, sizeof q,
                             &dsc, sizeof dsc, &got, NULL);
    CloseHandle(h);
    if (!ok || got < sizeof dsc || dsc.Version < sizeof dsc) return -1;
    return dsc.IncursSeekPenalty ? 1 : 0;
}

int xcache_dir(char *out, size_t cap)
{
    wchar_t path[520];
    static const wchar_t suffix[] = L"\\cmchen-sonar-cache";
    DWORD len = GetEnvironmentVariableW(L"LOCALAPPDATA", path, (DWORD)(sizeof path / sizeof *path));
    if (!len || len > (sizeof path - sizeof suffix) / sizeof *path) return 0;
    memcpy(path + len, suffix, sizeof suffix);
    if (!CreateDirectoryW(path, NULL) && GetLastError() != ERROR_ALREADY_EXISTS) return 0;
    return WideCharToMultiByte(CP_UTF8, 0, path, -1, out, (int)cap, NULL, NULL) > 0;
}

uint64_t xfile_id_make(uint64_t vol, uint64_t idx)
{
    return (vol << 32) ^ ((idx >> 32) * 0x9E3779B97F4A7C15ULL) ^ (uint64_t)(uint32_t)idx;
}

static wchar_t *dir_pattern(const char *u8path)
{
    /* 目录枚举模式串 "\\?\<abs>\*"：一次分配、一次转换。
     * 旧路是 fs_to_extended + realloc + wcscpy——每开一个目录 3 次 malloc / 2 次 free；
     * Windows 有八万多个目录，这就在枚举热路径上。实测（对照 exe 同参数、输出逐字节一致）：
     * System32 23k 项 -8.6%、Program Files 32k 项 -3.8%、Windows 246k 项 -1.0%。
     * 幅度不大，因为枚举本身就贴近系统调用上限（同机 Python 最简 scandir 在 Windows 上
     * 反而比本扫描器慢 18%）——省下的是"我们自己能省的那部分"。 */
    int n = (int)strlen(u8path);
    if (n <= 0) return NULL;
    int wn = MultiByteToWideChar(CP_UTF8, 0, u8path, n, NULL, 0);
    if (wn <= 0) return NULL;
    wchar_t *out = (wchar_t *)malloc((size_t)(wn + 7) * sizeof(wchar_t));
    if (!out) return NULL;
    out[0] = L'\\'; out[1] = L'\\'; out[2] = L'?'; out[3] = L'\\';
    if (MultiByteToWideChar(CP_UTF8, 0, u8path, n, out + 4, wn) <= 0) { free(out); return NULL; }
    for (int i = 0; i < wn; i++) if (out[4 + i] == L'/') out[4 + i] = L'\\';
    out[4 + wn] = L'\\'; out[4 + wn + 1] = L'*'; out[4 + wn + 2] = 0;
    return out;
}

static XDir *xdir_open_impl(const char *u8path, int guarded)
{
    XDir *d = (XDir *)calloc(1, sizeof(XDir));
    if (!d) return NULL;
    /* 首选批量枚举路线：目录句柄（FILE_FLAG_BACKUP_SEMANTICS 是枚举目录句柄的标配）
     * + 批量缓冲。小目录从 8 KiB 起步，大目录后续扩到 64 KiB。 */
    wchar_t local[512];
    wchar_t *w = fs_extended_into(u8path, local, 512) ? local : fs_to_extended(u8path);
    if (w) {
        DWORD share = FILE_SHARE_READ | FILE_SHARE_WRITE;
        DWORD flags = FILE_FLAG_BACKUP_SEMANTICS;
        if (guarded) flags |= FILE_FLAG_OPEN_REPARSE_POINT;
        else share |= FILE_SHARE_DELETE;
        HANDLE h = CreateFileW(w, FILE_LIST_DIRECTORY | (guarded ? FILE_READ_ATTRIBUTES : 0),
                               share, NULL, OPEN_EXISTING, flags, NULL);
        if (w != local) free(w);
        if (h != INVALID_HANDLE_VALUE && guarded) {
            FILE_ATTRIBUTE_TAG_INFO info;
            if (!GetFileInformationByHandleEx(h, FileAttributeTagInfo, &info, sizeof info) ||
                !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
                (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
                CloseHandle(h);
                h = INVALID_HANDLE_VALUE;
            }
        }
        if (h != INVALID_HANDLE_VALUE) {
            d->bufcap = XDIR_FIRST_BATCH;
            d->buf = (unsigned char *)malloc(d->bufcap);
            if (d->buf) {
                if (GetFileInformationByHandleEx(h, FileIdBothDirectoryInfo, d->buf, d->bufcap)) {
                    d->h = h;
                    d->fid_enum = 1;
                    d->buflen = d->bufcap;     /* 真实批次终点在走到最后一条时反推（见 fill_fid） */
                    d->bufpos = 0;
                    return d;
                }
                if (GetLastError() == ERROR_NO_MORE_FILES) {
                    d->h = h;
                    d->fid_enum = 1;
                    d->buflen = 0;
                    d->bufpos = 0;
                    return d;
                }
                free(d->buf);
                d->buf = NULL;
            }
            CloseHandle(h);
        }
    }
    if (guarded) { free(d); return NULL; }
    wchar_t *with = dir_pattern(u8path);
    if (!with) { free(d); return NULL; }
    WIN32_FIND_DATAW fd;
    HANDLE h2 = FindFirstFileExW(with, FindExInfoBasic, &fd, FindExSearchNameMatch,
                                 NULL, FIND_FIRST_EX_LARGE_FETCH);
    free(with);
    if (h2 == INVALID_HANDLE_VALUE) { free(d); return NULL; }
    d->h = h2; d->fd = fd; d->has_pending = 1;
    return d;
}

XDir *xdir_open(const char *u8path)
{
    return xdir_open_impl(u8path, 0);
}

XDir *xdir_open_guarded(const char *u8path)
{
    return xdir_open_impl(u8path, 1);
}

/* 兜底路线的填条目：与旧版逐字节同口径，fid 一律未知。
 * 内部失败（名字转不出来）返回 -1=枚举错误，绝不能 return 0——在 xdir_next 的
 * 契约里 0 是"目录干净结束"，内部失败冒充 EOF 会把本目录剩余条目静默吞掉
 * （N4，2026-10-05 审查）。 */
static int xdir_fill_find(XDir *d, XDirEnt *out)
{
    int cn = WideCharToMultiByte(CP_UTF8, 0, d->fd.cFileName, -1, d->name, (int)sizeof d->name, NULL, NULL);
    if (cn <= 0) {
        char *nm = fs_utf16_to_utf8(d->fd.cFileName);
        if (!nm) return -1;
        snprintf(d->name, sizeof d->name, "%s", nm);
        free(nm);
    }
    out->name = d->name;
    out->size = fs_find_data_size64(&d->fd);
    out->mtime = ((uint64_t)d->fd.ftLastWriteTime.dwHighDateTime << 32) | d->fd.ftLastWriteTime.dwLowDateTime;
    out->ctime = 0;   /* FindFirstFileExW 的 WIN32_FIND_DATAW 不带 change time：兜底路线只好留 0 */
    out->is_dir = fs_fd_is_dir(&d->fd) ? 1u : 0u;
    out->is_link = fs_fd_is_reparse(&d->fd) ? 1u : 0u;
    out->fid = 0;
    return 1;
}

/* 批量路线的填条目：名字不带 NUL（FileNameLength 是字节数），自己补。
 * 内部失败返回 -1=枚举错误（同 xdir_fill_find 的契约说明：0 会被当成"目录干净
 * 结束"，一条超长名的堆分配失败就把剩余条目全吞掉——N4）。 */
static int xdir_fill_fid(XDir *d, XDirEnt *out)
{
    FILE_ID_BOTH_DIR_INFO *di = (FILE_ID_BOTH_DIR_INFO *)(d->buf + d->bufpos);
    if (di->NextEntryOffset == 0) {
        /* 最后一条：API 不说本批写了几字节，按这条自身的实际长度反推批次终点 */
        d->buflen = d->bufpos + offsetof(FILE_ID_BOTH_DIR_INFO, FileName) + di->FileNameLength;
        d->bufpos = d->buflen;
    } else {
        d->bufpos += di->NextEntryOffset;
    }
    int wn = (int)(di->FileNameLength / sizeof(WCHAR));
    int cn = WideCharToMultiByte(CP_UTF8, 0, di->FileName, wn, d->name, (int)sizeof d->name - 1, NULL, NULL);
    if (cn <= 0) {
        /* 装不下（异种文件系统的超长名）：走堆分配，保持"截断而非丢条目"的旧行为 */
        wchar_t *wide = (wchar_t *)malloc(((size_t)wn + 1) * sizeof(WCHAR));
        if (!wide) return -1;
        memcpy(wide, di->FileName, (size_t)wn * sizeof(WCHAR));
        wide[wn] = 0;
        char *nm = fs_utf16_to_utf8(wide);
        free(wide);
        if (!nm) return -1;
        snprintf(d->name, sizeof d->name, "%s", nm);
        free(nm);
    } else {
        d->name[cn] = 0;
    }
    out->name = d->name;
    out->size = (uint64_t)di->EndOfFile.QuadPart;
    out->mtime = (uint64_t)di->LastWriteTime.QuadPart;
    out->ctime = (uint64_t)di->ChangeTime.QuadPart;   /* NTFS 的"元数据变更时间"：批量枚举白拿 */
    out->is_dir = (di->FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ? 1u : 0u;
    out->is_link = (di->FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) ? 1u : 0u;
    out->fid = (uint64_t)di->FileId.QuadPart;
    return 1;
}

int xdir_next(XDir *d, XDirEnt *out)
{
    if (!d || !out) return 0;
    if (d->fid_enum) {
        if (d->bufpos >= d->buflen) {
            if (d->bufcap == XDIR_FIRST_BATCH && d->buflen >= XDIR_FIRST_BATCH / 2) {
                /* 这一批已消费完。接近填满时扩大后续批次，中小目录保留原缓冲。 */
                unsigned char *more = (unsigned char *)realloc(d->buf, XDIR_BATCH);
                if (more) { d->buf = more; d->bufcap = XDIR_BATCH; }
            }
            if (!GetFileInformationByHandleEx(d->h, FileIdBothDirectoryInfo, d->buf, d->bufcap)) {
                return GetLastError() == ERROR_NO_MORE_FILES ? 0 : -1;
            }
            d->buflen = d->bufcap;
            d->bufpos = 0;
        }
        return xdir_fill_fid(d, out);
    }
    if (d->has_pending) { d->has_pending = 0; return xdir_fill_find(d, out); }
    if (FindNextFileW(d->h, &d->fd)) return xdir_fill_find(d, out);
    DWORD e = GetLastError();
    return (e == ERROR_NO_MORE_FILES) ? 0 : -1;
}

void xdir_close(XDir *d)
{
    if (!d) return;
    if (d->h != INVALID_HANDLE_VALUE) {
        if (d->fid_enum) CloseHandle(d->h);
        else FindClose(d->h);
    }
    free(d->buf);
    free(d);
}

/* ---------- 单路径属性 ---------- */

int xstat_status(const char *u8, uint64_t *size, int *is_dir, int *is_link)
{
    wchar_t *w = fs_to_extended(u8);
    if (!w) return -1;
    DWORD a = GetFileAttributesW(w);
    if (a == INVALID_FILE_ATTRIBUTES) {
        DWORD error = GetLastError();
        free(w);
        return error == ERROR_FILE_NOT_FOUND || error == ERROR_PATH_NOT_FOUND ? 0 : -1;
    }
    if (is_dir) *is_dir = (a & FILE_ATTRIBUTE_DIRECTORY) ? 1 : 0;
    if (is_link) *is_link = (a & FILE_ATTRIBUTE_REPARSE_POINT) ? 1 : 0;
    if (size) {
        *size = 0;
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW(w, &fd);   /* 属性结构不带大小，按精确名查一次拿它自己 */
        if (h != INVALID_HANDLE_VALUE) { *size = fs_find_data_size64(&fd); FindClose(h); }
    }
    free(w);
    return 1;
}

int xstat(const char *u8, uint64_t *size, int *is_dir, int *is_link)
{
    return xstat_status(u8, size, is_dir, is_link) > 0;
}

char *xrealpath_utf8(const char *utf8)
{
    /* 打开"路径本身"（目录要 FILE_FLAG_BACKUP_SEMANTICS；0 访问权不惊动独占锁），
     * 再让 GetFinalPathNameByHandleW 把整条链上的 junction/符号链接解析成最终落点。
     * 词法前缀看不见链接背后的真实位置——删除授权必须用这里的结果（P0-7）。 */
    wchar_t *w = fs_to_extended(utf8);
    if (!w) return NULL;
    HANDLE h = CreateFileW(w, 0, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                           NULL, OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS, NULL);
    free(w);
    if (h == INVALID_HANDLE_VALUE) return NULL;
    wchar_t stackbuf[MAX_PATH];
    DWORD need = GetFinalPathNameByHandleW(h, stackbuf, MAX_PATH, 0);
    wchar_t *big = NULL, *name = stackbuf;
    if (need == 0) { CloseHandle(h); return NULL; }
    if (need >= MAX_PATH) {   /* 装不下：按报来的长度再来一次 */
        big = (wchar_t *)malloc(((size_t)need + 1) * sizeof(wchar_t));
        if (!big || GetFinalPathNameByHandleW(h, big, need, 0) == 0) {
            free(big);
            CloseHandle(h);
            return NULL;
        }
        name = big;
    }
    CloseHandle(h);
    /* 剥 \\?\ 前缀（UNC 形态 \\?\UNC\server\share 还原成 \\server\share） */
    wchar_t *p = name;
    if (p[0] == L'\\' && p[1] == L'\\' && p[2] == L'?' && p[3] == L'\\') {
        p += 4;
        if (p[0] == L'U' && p[1] == L'N' && p[2] == L'C' && p[3] == L'\\') {
            size_t rl = wcslen(p);
            memmove(p + 2, p + 4, (rl - 3) * sizeof(wchar_t));
            p[0] = L'\\'; p[1] = L'\\';   /* "UNC\server\share" → "\\server\share" */
        }
    }
    char *out = fs_utf16_to_utf8(p);
    free(big);
    return out;
}

int xset_writable(const char *u8)
{
    wchar_t *w = fs_to_extended(u8);
    if (!w) return 0;
    DWORD a = GetFileAttributesW(w);
    int ok = 0;
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_READONLY))
        ok = SetFileAttributesW(w, a & ~(DWORD)FILE_ATTRIBUTE_READONLY) ? 1 : 0;
    else
        ok = (a != INVALID_FILE_ATTRIBUTES);
    free(w);
    return ok;
}

int xunlink(const char *u8)
{
    wchar_t *w = fs_to_extended(u8);
    if (!w) return 0;
    int ok = DeleteFileW(w) ? 1 : 0;
    free(w);
    return ok;
}

/* 见 xplat.h：自管目录痕迹清理用；失败=0（本程序不做"重试/报错"处理）。 */
int xremove_quiet(const char *u8)
{
    wchar_t *w = fs_to_extended(u8);
    if (!w) return 0;
    int ok = DeleteFileW(w) ? 1 : 0;
    if (!ok) ok = RemoveDirectoryW(w) ? 1 : 0;   /* 万一是目录项（空目录）也顺手摘掉 */
    free(w);
    return ok;
}

int xrmdir(const char *u8)
{
    wchar_t *w = fs_to_extended(u8);
    if (!w) return 0;
    int ok = RemoveDirectoryW(w) ? 1 : 0;
    free(w);
    return ok;
}

/* xwipe_tree 的递归体：dir 是带 \\?\ 前缀、末尾不带反斜杠的宽路径。
 * 返回 1 = 这棵子树已经不存在。只读属性先摘掉再删（profile 里有只读的 .pak）。
 * 重解析点（junction / symlink）只摘链接本身，绝不递归进去——否则顺着
 * junction 会把链接目标整个删掉，那是"删到别处"的事故。 */
static int wipe_tree_w(const wchar_t *dir)
{
    /* Keep each directory (including the root) open without delete sharing
     * while resolving children by name. Never open a reparse target. */
    HANDLE guard = CreateFileW(dir, FILE_LIST_DIRECTORY | FILE_READ_ATTRIBUTES,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING,
                               FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
    if (guard == INVALID_HANDLE_VALUE) return 0;
    FILE_ATTRIBUTE_TAG_INFO info;
    if (!GetFileInformationByHandleEx(guard, FileAttributeTagInfo, &info, sizeof info) ||
        !(info.FileAttributes & FILE_ATTRIBUTE_DIRECTORY) ||
        (info.FileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
        CloseHandle(guard);
        return 0;
    }
    wchar_t pat[1200];
    int pn = _snwprintf(pat, 1200, L"%s\\*", dir);
    if (pn < 0 || pn >= 1200) { CloseHandle(guard); return 0; }
    pat[1199] = 0;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW(pat, &fd);
    if (h == INVALID_HANDLE_VALUE) {
        DWORD err = GetLastError();
        CloseHandle(guard);
        return err == ERROR_FILE_NOT_FOUND && RemoveDirectoryW(dir);
    }
    int all = 1;
    do {
        if (fd.cFileName[0] == L'.' &&
            (fd.cFileName[1] == 0 || (fd.cFileName[1] == L'.' && fd.cFileName[2] == 0)))
            continue;                              /* 跳过 . 与 .. */
        wchar_t child[1200];
        if (_snwprintf(child, 1200, L"%s\\%s", dir, fd.cFileName) < 0) { all = 0; continue; }
        child[1199] = 0;
        int ok;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) {
                ok = RemoveDirectoryW(child);
                if (!ok) { SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL); ok = RemoveDirectoryW(child); }
            } else {
                ok = wipe_tree_w(child);
            }
        } else {
            ok = DeleteFileW(child);
            if (!ok) { SetFileAttributesW(child, FILE_ATTRIBUTE_NORMAL); ok = DeleteFileW(child); }
        }
        if (!ok) all = 0;
    } while (FindNextFileW(h, &fd));
    if (GetLastError() != ERROR_NO_MORE_FILES) all = 0;
    FindClose(h);
    CloseHandle(guard);
    /* Do not perform path-based attribute writes after releasing the guard. */
    return all && RemoveDirectoryW(dir);
}

/* 见 xplat.h：自管目录整体清理用。 */
int xwipe_tree(const char *u8)
{
    wchar_t *w = fs_to_extended(u8);
    if (!w) return 0;
    DWORD attrs = GetFileAttributesW(w);
    DWORD err = attrs == INVALID_FILE_ATTRIBUTES ? GetLastError() : ERROR_SUCCESS;
    int ok = attrs == INVALID_FILE_ATTRIBUTES
           ? (err == ERROR_FILE_NOT_FOUND || err == ERROR_PATH_NOT_FOUND)
           : wipe_tree_w(w);
    free(w);
    return ok;
}

int xmkdir_p(const char *u8)
{
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    if (!w) return 0;
    wchar_t tmp[1200];
    size_t n = wcslen(w);
    if (n >= 1200) { free(w); return 0; }
    wcscpy(tmp, w);
    for (size_t i = 3; i <= n; i++) {
        if (tmp[i] == L'\\' || tmp[i] == L'/' || tmp[i] == 0) {
            wchar_t save = tmp[i];
            tmp[i] = 0;
            CreateDirectoryW(tmp, NULL);   /* 已存在也无所谓 */
            tmp[i] = save;
            if (save == 0) break;
        }
    }
    free(w);
    return GetFileAttributesW(tmp) != INVALID_FILE_ATTRIBUTES;
}

int xrename_replace(const char *from_u8, const char *to_u8)
{
    wchar_t *a = fs_utf8_to_utf16(from_u8, -1);
    wchar_t *b = fs_utf8_to_utf16(to_u8, -1);
    int ok = 0;
    if (a && b) ok = MoveFileExW(a, b, MOVEFILE_REPLACE_EXISTING) ? 1 : 0;
    free(a); free(b);
    return ok;
}

/* ---------- 只读文件句柄（去重） ---------- */

int xfile_open_ro(XFile *f, const char *u8)
{
    wchar_t local[512];
    wchar_t *w = fs_extended_into(u8, local, 512) ? local : fs_to_extended(u8);
    if (!w) return 0;
    f->handle = CreateFileW(w, GENERIC_READ,
                            FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE,
                            NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (w != local) free(w);
    return f->handle != INVALID_HANDLE_VALUE;
}

int xfile_pread(XFile *f, uint64_t off, void *buf, size_t n, size_t *got)
{
    if (!f) return 0;
    /* 偏移走 OVERLAPPED 传给 ReadFile：省掉 SetFilePointerEx 那趟系统调用
     * （初筛每文件两次 pread、校验幕每 64KB 一次，全是两趟变一趟）。文档明确
     * 支持同步句柄传 OVERLAPPED 时 Offset/OffsetHigh 生效，且不移动句柄文件
     * 位置——与 POSIX pread 的语义从此对齐。 */
    OVERLAPPED ov;
    memset(&ov, 0, sizeof ov);
    ov.Offset = (DWORD)off;
    ov.OffsetHigh = (DWORD)(off >> 32);
    DWORD rd = 0;
    if (!ReadFile(f->handle, buf, (DWORD)n, &rd, &ov)) {
        /* OVERLAPPED 读取的 EOF 是"错误"不是"成功零字节"：起读点恰好在文件尾时
         * 返回 FALSE + ERROR_HANDLE_EOF（旧 SetFilePointerEx+ReadFile 是 TRUE+0）。
         * 不翻译回去，每个恰好 64KB 整数倍大小的文件都会在校验幕被误判读失败。 */
        if (GetLastError() != ERROR_HANDLE_EOF) return 0;
        rd = 0;
    }
    if (got) *got = rd;
    return 1;
}

int xfile_lower_io(XFile *f)
{
    /* 句柄级 I/O 优先级提示（Vista/Win7 起）。语义：这条句柄上的读请求进磁盘队列时
     * 排在"普通"请求后面——前台应用、系统维护的 I/O 先走，我们不抢。盘闲着的时候
     * 我们的读照样满速，所以是"让路"不是"降速"。MinGW 的 winbase.h/minwinbase.h 里
     * IoPriorityHintVeryLow 与 FileIoPriorityHintInfo 都在（实测可直接用）。
     * 失败一律静默：提示不是功能，设不上也要照常扫。 */
    if (!f || f->handle == INVALID_HANDLE_VALUE) return 0;
    FILE_IO_PRIORITY_HINT_INFO hint;
    hint.PriorityHint = IoPriorityHintVeryLow;
    return SetFileInformationByHandle(f->handle, FileIoPriorityHintInfo,
                                      &hint, (DWORD)sizeof hint) ? 1 : 0;
}

int xfile_ident(XFile *f, uint64_t *id)
{
    BY_HANDLE_FILE_INFORMATION fi;
    if (!f || !id) return 0;
    if (!GetFileInformationByHandle(f->handle, &fi)) return 0;
    *id = xfile_id_make(fi.dwVolumeSerialNumber,
                        ((uint64_t)fi.nFileIndexHigh << 32) | fi.nFileIndexLow);
    return 1;
}

/* 联网取回标记：老 MinGW 头可能缺这两个常量（Win8.1/1809 SDK 起才有），补定义 */
#ifndef FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS
#define FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS 0x00400000
#endif
#ifndef FILE_ATTRIBUTE_RECALL_ON_OPEN
#define FILE_ATTRIBUTE_RECALL_ON_OPEN 0x00040000
#endif

int xfile_is_offline(XFile *f)
{
    if (!f) return 0;
    /* 仅查询云端/离线标记需要的属性。文件系统不支持该信息类时用完整查询兜底。 */
    DWORD attrs;
    FILE_ATTRIBUTE_TAG_INFO tag;
    if (GetFileInformationByHandleEx(f->handle, FileAttributeTagInfo, &tag, sizeof tag)) {
        attrs = tag.FileAttributes;
    } else {
        BY_HANDLE_FILE_INFORMATION info;
        if (!GetFileInformationByHandle(f->handle, &info)) return 0;
        attrs = info.dwFileAttributes;
    }
    DWORD mask = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_VIRTUAL | FILE_ATTRIBUTE_REPARSE_POINT |
                 FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN;
    return (attrs & mask) != 0;
}

void xfile_close(XFile *f)
{
    if (!f) return;
    CloseHandle(f->handle);
}

/* ---------- 卷 ---------- */

int xvolumes(XVolume *out, int cap)
{
    if (!out || cap <= 0) return 0;
    wchar_t buf[1024];
    DWORD n = GetLogicalDriveStringsW(1024, buf);
    int cnt = 0;
    if (n == 0 || n > 1024) return 0;
    for (DWORD i = 0; buf[i] && cnt < cap; i += wcslen(buf + i) + 1) {
        UINT t = GetDriveTypeW(buf + i);
        XVolume *v = &out[cnt];
        memset(v, 0, sizeof(*v));
        char *lu = fs_utf16_to_utf8(buf + i);   /* "C:\"（含尾反斜杠，与旧 emit_disks 同口径） */
        if (lu) { snprintf(v->path, sizeof v->path, "%s", lu); free(lu); }
        if (!v->path[0]) continue;
        v->type = t == DRIVE_FIXED ? XVOL_FIXED : t == DRIVE_REMOVABLE ? 2
                : t == DRIVE_CDROM ? 3 : t == DRIVE_REMOTE ? 4 : 5;
        if (t == DRIVE_FIXED || t == DRIVE_REMOVABLE) {
            ULARGE_INTEGER a, b, c;
            if (GetDiskFreeSpaceExW(buf + i, &a, &b, &c)) {
                v->total = b.QuadPart;
                v->free_b = c.QuadPart;
                v->used = b.QuadPart > c.QuadPart ? b.QuadPart - c.QuadPart : 0;
            }
            wchar_t lab[MAX_PATH + 1] = L"";
            DWORD sn, mcl, flags;
            GetVolumeInformationW(buf + i, lab, MAX_PATH, &sn, &mcl, &flags, NULL, 0);
            char *lu2 = fs_utf16_to_utf8(lab);
            if (lu2) { snprintf(v->label, sizeof v->label, "%s", lu2); free(lu2); }
        }
        cnt++;
    }
    return cnt;
}

int xvolume_used(const char *u8, uint64_t *used)
{
    if (!u8 || !used) return 0;
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    ULARGE_INTEGER a, b, c;
    int ok = w && GetDiskFreeSpaceExW(w, &a, &b, &c);
    free(w);
    if (!ok) return 0;
    *used = b.QuadPart - c.QuadPart;
    return 1;
}

/* ---------- 时间 ---------- */

uint64_t xtick_ms(void) { return GetTickCount64(); }
uint32_t xtick32_ms(void) { return (uint32_t)GetTickCount(); }
void xsleep_ms(unsigned ms) { Sleep(ms); }

int xfile_mtime(const char *u8, struct tm *out)
{
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!w || !GetFileAttributesExW(w, GetFileExInfoStandard, &fa)) { free(w); return 0; }
    free(w);
    FILETIME ft;
    SYSTEMTIME st;
    FileTimeToLocalFileTime(&fa.ftLastWriteTime, &ft);
    FileTimeToSystemTime(&ft, &st);
    memset(out, 0, sizeof *out);
    out->tm_year = st.wYear - 1900;
    out->tm_mon = st.wMonth - 1;
    out->tm_mday = st.wDay;
    out->tm_hour = st.wHour;
    out->tm_min = st.wMinute;
    out->tm_sec = st.wSecond;
    return 1;
}

/* ---------- 随机 / 清零 ---------- */

int xrandom(void *buf, size_t n)
{
    if (!buf || !n) return 0;
    if (BCryptGenRandom(NULL, buf, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG) >= 0) return 1;
    return 0;   /* 失败即失败：调用方（token_generate）会拒绝启动，绝不用可预测的弱随机兜底 */
}

void xsecure_zero(void *p, size_t n) { if (p && n) SecureZeroMemory(p, n); }

/* ---------- 线程与同步 ---------- */

void xmutex_init(XMutex *m) { InitializeCriticalSection((CRITICAL_SECTION *)(void *)m); }
void xmutex_lock(XMutex *m) { EnterCriticalSection((CRITICAL_SECTION *)(void *)m); }
void xmutex_unlock(XMutex *m) { LeaveCriticalSection((CRITICAL_SECTION *)(void *)m); }
void xmutex_destroy(XMutex *m) { DeleteCriticalSection((CRITICAL_SECTION *)(void *)m); }

struct XEvent { HANDLE h; };

XEvent *xevent_create(void)
{
    HANDLE h = CreateEventW(NULL, TRUE, FALSE, NULL);   /* 手动复位 */
    if (!h) return NULL;
    XEvent *e = (XEvent *)malloc(sizeof(XEvent));
    if (!e) { CloseHandle(h); return NULL; }
    e->h = h;
    return e;
}
int xevent_set(XEvent *e) { return e && SetEvent(e->h); }
int xevent_wait(XEvent *e, unsigned timeout_ms)
{
    if (!e) return 0;
    return WaitForSingleObject(e->h, timeout_ms) == WAIT_OBJECT_0;
}
void xevent_free(XEvent *e) { if (e) { CloseHandle(e->h); free(e); } }

struct XThread { HANDLE h; };
typedef struct { XThreadFn fn; void *arg; } TCtx;

static DWORD WINAPI xthread_tramp(LPVOID p)
{
    TCtx *c = (TCtx *)p;
    XThreadFn fn = c->fn;
    void *arg = c->arg;
    free(c);
    fn(arg);
    return 0;
}

XThread *xthread_create(XThreadFn fn, void *arg)
{
    TCtx *c = (TCtx *)malloc(sizeof(TCtx));
    if (!c) return NULL;
    c->fn = fn; c->arg = arg;
    HANDLE h = CreateThread(NULL, 0, xthread_tramp, c, 0, NULL);
    if (!h) { free(c); return NULL; }
    XThread *t = (XThread *)malloc(sizeof(XThread));
    if (!t) { CloseHandle(h); return NULL; }
    t->h = h;
    return t;
}

int xthread_wait(XThread **slot, unsigned timeout_ms)
{
    if (!slot || !*slot) return 1;
    XThread *t = *slot;
    *slot = NULL;
    if (WaitForSingleObject(t->h, timeout_ms) == WAIT_OBJECT_0) {
        CloseHandle(t->h);
        free(t);
        return 1;
    }
    /* 超时：句柄与结构留在这里不回收，调用方可以再 wait 或 abandon */
    *slot = t;
    return 0;
}

void xthread_abandon(XThread **slot)
{
    if (!slot || !*slot) return;
    CloseHandle((*slot)->h);   /* 线程照跑，句柄与结构不再需要（进程通常正在退出） */
    free(*slot);
    *slot = NULL;
}

int32_t xatomic_load32(const volatile int32_t *p)
{
    return (int32_t)InterlockedCompareExchange((volatile LONG *)(uintptr_t)p, 0, 0);
}
void xatomic_store32(volatile int32_t *p, int32_t v)
{
    InterlockedExchange((volatile LONG *)(uintptr_t)p, (LONG)v);
}
int32_t xatomic_cas32(volatile int32_t *p, int32_t cmp, int32_t ex)
{
    return (int32_t)InterlockedCompareExchange((volatile LONG *)(uintptr_t)p, (LONG)ex, (LONG)cmp);
}
int32_t xatomic_xchg32(volatile int32_t *p, int32_t v)
{
    return (int32_t)InterlockedExchange((volatile LONG *)(uintptr_t)p, (LONG)v);
}
int32_t xatomic_inc32(volatile int32_t *p)
{
    return (int32_t)InterlockedIncrement((volatile LONG *)(uintptr_t)p);
}
int32_t xatomic_dec32(volatile int32_t *p)
{
    return (int32_t)InterlockedDecrement((volatile LONG *)(uintptr_t)p);
}

/* ---------- 网络 ---------- */

int xnet_init(void)
{
    static volatile LONG once;
    if (InterlockedCompareExchange(&once, 1, 0) != 0) return 0;
    WSADATA wsa;
    return WSAStartup(MAKEWORD(2, 2), &wsa) == 0 ? 0 : -1;
}

int xnet_pending(xsock ls, int ms)
{
    fd_set rf;
    FD_ZERO(&rf);
    FD_SET(ls, &rf);
    struct timeval tv;
    tv.tv_sec = ms / 1000;
    tv.tv_usec = (ms % 1000) * 1000;
    int sr = select(0, &rf, NULL, NULL, &tv);   /* Windows 忽略 nfds */
    return sr > 0;
}

int xnet_read_ready(const xsock *socks, unsigned char *ready, size_t count, int ms)
{
    if (!count || count > FD_SETSIZE) return 0;
    fd_set set;
    FD_ZERO(&set);
    for (size_t i = 0; i < count; ++i) if (socks[i] != XSOCK_INVALID) FD_SET(socks[i], &set);
    struct timeval timeout = { ms / 1000, (ms % 1000) * 1000 };
    if (select(0, &set, NULL, NULL, &timeout) <= 0) return 0;
    for (size_t i = 0; i < count; ++i) ready[i] = FD_ISSET(socks[i], &set) != 0;
    return 1;
}

int xnet_set_io_timeout(xsock s, int ms)
{
    DWORD tv = (DWORD)ms;   /* winsock 收/发超时直接吃 DWORD 毫秒 */
    if (setsockopt(s, SOL_SOCKET, SO_RCVTIMEO, (const char *)&tv, sizeof tv) != 0) return -1;
    if (setsockopt(s, SOL_SOCKET, SO_SNDTIMEO, (const char *)&tv, sizeof tv) != 0) return -1;
    return 0;
}

int xnet_send(xsock s, const void *buf, size_t len)
{
    return send(s, (const char *)buf, (int)len, 0);
}

int xnet_recv(xsock s, void *buf, size_t len)
{
    return recv(s, (char *)buf, (int)len, 0);
}

/* ---------- Shell ---------- */

int xlaunch_url(const char *url)
{
    if (!url) return 0;
    return (INT_PTR)ShellExecuteA(NULL, "open", url, NULL, NULL, SW_SHOWNORMAL) > 32;
}

int xlaunch_path(const char *u8)
{
    if (!u8 || !u8[0]) return 0;
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    if (!w) return 0;
    int ok = 0;
    wchar_t *wext = fs_to_extended(u8);
    DWORD at = wext ? GetFileAttributesW(wext) : INVALID_FILE_ATTRIBUTES;
    free(wext);
    if (at != INVALID_FILE_ATTRIBUTES) {
        if (at & FILE_ATTRIBUTE_DIRECTORY) {
            ok = (INT_PTR)ShellExecuteW(NULL, L"open", w, NULL, NULL, SW_SHOWNORMAL) > 32;
        } else {
            /* 文件：用 explorer 的 /select 在管理器里定位选中（与旧 /api/open 同口径）。
             * wcscpy/wcscat 拼，别用 swprintf：%s 在 MinGW 宽格式化里当窄串会截断路径。 */
            wchar_t *args = (wchar_t *)malloc((wcslen(w) + 12) * sizeof(wchar_t));
            if (args) {
                wcscpy(args, L"/select,\"");
                wcscat(args, w);
                wcscat(args, L"\"");
                ok = (INT_PTR)ShellExecuteW(NULL, L"open", L"explorer.exe", args, NULL, SW_SHOWNORMAL) > 32;
                free(args);
            }
        }
    }
    free(w);
    return ok;
}

int xtrash_items(XTrashItem *out, int cap)
{
    if (!out || cap <= 0) return 0;
    wchar_t buf[1024];
    DWORD n = GetLogicalDriveStringsW(1024, buf);
    int cnt = 0;
    if (n == 0 || n > 1024) return 0;
    for (DWORD i = 0; buf[i] && cnt < cap; i += wcslen(buf + i) + 1) {
        if (GetDriveTypeW(buf[i] ? buf + i : buf) != DRIVE_FIXED) continue;
        SHQUERYRBINFO rb;
        memset(&rb, 0, sizeof rb);
        rb.cbSize = sizeof rb;
        if (!SUCCEEDED(SHQueryRecycleBinW(buf + i, &rb))) continue;
        char *lu = fs_utf16_to_utf8(buf + i);   /* "C:\"（与旧 /api/recycle 同口径） */
        if (!lu) continue;
        snprintf(out[cnt].letter, sizeof out[cnt].letter, "%s", lu);
        free(lu);
        out[cnt].bytes = (uint64_t)rb.i64Size;
        out[cnt].count = (uint64_t)rb.i64NumItems;
        cnt++;
    }
    return cnt;
}

int xtrash_query(uint64_t *bytes, uint64_t *count)
{
    XTrashItem it[XMAX_VOLUMES];
    int n = xtrash_items(it, XMAX_VOLUMES);
    uint64_t total = 0, totaln = 0;
    for (int i = 0; i < n; i++) { total += it[i].bytes; totaln += it[i].count; }
    if (bytes) *bytes = total;
    if (count) *count = totaln;
    return 0;
}

int xtrash_open_bin(void)
{
    return (INT_PTR)ShellExecuteW(NULL, L"open", L"shell:RecycleBinFolder", NULL, NULL, SW_SHOWNORMAL) > 32;
}

/* ---------- 控制台 ---------- */

void xconsole_utf8(void) { SetConsoleOutputCP(65001); }
void xconsole_title(const char *u8)
{
    wchar_t *w = fs_utf8_to_utf16(u8, -1);
    if (w) { SetConsoleTitleW(w); free(w); }
}

const char *xtemp_dir(void)
{
    static char buf[MAX_PATH + 8] = "";
    if (!buf[0]) {
        DWORD n = GetTempPathA((DWORD)sizeof buf - 16, buf);
        if (!n || n >= sizeof buf - 16) snprintf(buf, sizeof buf, ".\\");
        /* GetTempPathA 自带尾反斜杠；兜底 ".\" 也算有分隔符 */
    }
    return buf;
}
