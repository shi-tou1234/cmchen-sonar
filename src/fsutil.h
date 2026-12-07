/* fsutil: UTF-8/UTF-16 转换、宽路径拼接、长路径前缀。
 * 约定：内存中的路径一律 UTF-8；只有调用 Win32 W API 时转 UTF-16。
 * 跨平台拆分：可移植代码只用 fs_path_join（POSIX 也能编）；
 * 宽字符那几件是 Windows 专属（trash.c/appwin.c/pickdir.c 等专用 TU 用），按平台裁。 */
#ifndef FSUTIL_H
#define FSUTIL_H

#include <stddef.h>
#include <stdint.h>

/* 拼接 UTF-8 路径 a\b（自动处理反斜杠，输入输出都不带长路径前缀）——三平台通用 */
char *fs_path_join(const char *a, const char *b);

#ifdef _WIN32

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1 /* 瘦身 windows.h（少拉 winuser 等）；早期因与 raylib 同名函数冲突而必开，raylib 退役后保留为惯例 */
#endif
#include <windows.h>

/* UTF-8(最多 n 字节, 可不以 NUL 结尾) -> UTF-16：返回 malloc 的宽串(带 NUL)，失败 NULL */
wchar_t *fs_utf8_to_utf16(const char *s, int n);
/* UTF-16 -> UTF-8：返回 malloc，失败 NULL */
char *fs_utf16_to_utf8(const wchar_t *w);

/* 生成 \\?\ 长路径前缀的 UTF-16 形式：
 * 输入必须是绝对 UTF-8 盘路径(如 "D:/x/y" 或 "D:\\x\\y")。返回 malloc 宽串。 */
int fs_extended_into(const char *utf8_abs, wchar_t *out, int cap);  /* 容量按 UTF-16 单元计，含 NUL */
wchar_t *fs_to_extended(const char *utf8_abs);

/* WIN32_FIND_DATAW 拼 64 位文件大小 */
static inline uint64_t fs_find_data_size64(const WIN32_FIND_DATAW *fd)
{
    return ((uint64_t)fd->nFileSizeHigh << 32) | (uint64_t)fd->nFileSizeLow;
}

/* 是目录？（含重解析点的 FILE_ATTRIBUTE_DIRECTORY 也算，由调用方过滤） */
static inline int fs_fd_is_dir(const WIN32_FIND_DATAW *fd)
{
    return (fd->dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
}
/* 重解析点(junction/符号链接等)：扫描必须排除，防无限递归 */
static inline int fs_fd_is_reparse(const WIN32_FIND_DATAW *fd)
{
    return (fd->dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) != 0;
}

#endif /* _WIN32 */

#endif
