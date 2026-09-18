/* squarified treemap 布局：纯函数，不依赖 raylib/Win32，可单测。 */
#ifndef TREEMAP_H
#define TREEMAP_H

#include <stdint.h>

typedef struct { int x, y, w, h; } TMRect;
typedef struct { void *id; uint64_t size; TMRect rect; } TMItem;

/* 就地布局 n 个 item（size>0；0 视为 1 保底可见）。
 * 返回 0 成功。规则：面积和 == 父矩形面积（整数精确铺满）；
 * 每个非退化矩形长宽比 max(w/h,h/w) < 2.01（squarified 性质）。
 * out 顺序=输入顺序（rect 字段写回）。 */
int tm_squarify(TMItem *items, int n, TMRect parent);

/* 长宽比辅助（单测用） */
double tm_aspect(const TMRect *r);

#endif
