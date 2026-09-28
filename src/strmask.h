/* strmask —— 敏感字符串掩码的解码器（与 tools/gen_strblob.py 对拍）。
 *
 * 掩码=splitmix64 流逐字节异或（固定种子；生成器与这里各一份实现，必须一致）。
 * 这不是加密：知道算法就能解开——目的只是让 `strings`/静态扫可打印字符拿不到明文，
 * 把"随手扒"的成本抬上一档（与 README 已知边界一致）。 */
#ifndef STRMASK_H
#define STRMASK_H

#include <stddef.h>

/* 把 enc[0..len) 解到 out（补 NUL）；cap 不足则截断。 */
void ds_unmask(const unsigned char *enc, unsigned len, char *out, size_t cap);

/* 单串便捷：解到调用方缓冲并返回 buf（buf 不足时截断）。 */
const char *ds_unmask_str(const unsigned char *enc, unsigned len, char *buf, size_t cap);

#endif
