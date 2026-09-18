/* fsutil: UTF-8/UTF-16 转换、宽路径拼接、长路径前缀 —— 全工程底层。
 * 约定：内存中的路径一律 UTF-8；只有调用 Win32 W API 时转 UTF-16。 */
#ifndef FSUTIL_H
#define FSUTIL_H

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1 /* 必须：winuser 的 CloseWindow/ShowCursor 宏与 raylib 同名函数冲突 */
#endif
#include <windows.h>
#include <stddef.h>
#include <stdint.h>

/* UTF-8(最多 n 字节, 可不以 NUL 结尾) -> UTF-16：返回 malloc 的宽串(带 NUL)，失败 NULL */
wchar_t *fs_utf8_to_utf16(const char *s, int n);
/* UTF-16 -> UTF-8：返回 malloc，失败 NULL */
char *fs_utf16_to_utf8(const wchar_t *w);

/* 拼接 UTF-8 路径 a\b（自动处理反斜杠，输入输出都不带长路径前缀） */
char *fs_path_join(const char *a, const char *b);

/* 生成 \\?\ 长路径前缀的 UTF-16 形式：
 * 输入必须是绝对 UTF-8 盘路径(如 "D:/x/y" 或 "D:\\x\\y")。返回 malloc 宽串。 */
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

#endif
