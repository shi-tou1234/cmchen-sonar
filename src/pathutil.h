/* 可移植的路径字符串工具。
 *
 * 与 fsutil.h 的分工：fsutil 是 Windows 专用（UTF-16 转换、\\?\ 长路径前缀），
 * 这里只做"纯字符串"的路径拼接——三平台完全一样，所以单独拆出来，
 * 免得 POSIX 侧为了拼一个路径被迫 include windows.h。 */
#ifndef PATHUTIL_H
#define PATHUTIL_H

#include <stddef.h>

/* 拼接 a/b：自动补分隔符、吃掉 b 的前导分隔符。结果一律 '/' 风格。
 * 返回 malloc 的串，失败 NULL。a 为空时返回 b 的副本。 */
char *path_join(const char *a, const char *b);

/* 去掉尾部分隔符（保留根："C:/" 与 "/" 不动）。就地修改，返回长度。 */
size_t path_strip_trailing_sep(char *p);

/* 取路径的最后一段（"a/b/c" → "c"；"C:/" → "C:"）。返回指向 p 内部的指针。 */
const char *path_basename(const char *p);

#endif /* PATHUTIL_H */
