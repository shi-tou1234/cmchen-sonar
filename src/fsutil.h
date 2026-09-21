/* Windows 专用底层工具：UTF-16 转换与 \\?\ 长路径前缀。
 *
 * 这个文件**只**在 Windows 上编译（POSIX 侧路径本来就是 UTF-8 字节串，不需要任何转换）。
 * 所以整个头文件用 DS_OS_WINDOWS 包住：POSIX 侧一旦误 include，会在编译期就报错，
 * 而不是悄悄编出一堆没有意义的转换函数。
 *
 * 纯字符串的路径拼接（三平台一样）已经搬到 pathutil.h。 */
#ifndef FSUTIL_H
#define FSUTIL_H

#include "plat.h"

#if DS_OS_WINDOWS

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN 1 /* 必须：winuser 的 CloseWindow/ShowCursor 宏会撞名 */
#endif
#include <windows.h>

/* UTF-8(最多 n 字节, 可不以 NUL 结尾) -> UTF-16：返回 malloc 的宽串(带 NUL)，失败 NULL */
wchar_t *fs_utf8_to_utf16(const char *s, int n);
/* UTF-16 -> UTF-8：返回 malloc，失败 NULL */
char *fs_utf16_to_utf8(const wchar_t *w);

/* 生成 \\?\ 长路径前缀的 UTF-16 形式：
 * 输入必须是绝对 UTF-8 盘路径(如 "D:/x/y" 或 "D:\\x\\y")。返回 malloc 宽串。
 * 260 字符以上的路径只有这种形式才查得动（否则一律假报"找不到"）。 */
wchar_t *fs_to_extended(const char *utf8_abs);

#endif /* DS_OS_WINDOWS */
#endif /* FSUTIL_H */
