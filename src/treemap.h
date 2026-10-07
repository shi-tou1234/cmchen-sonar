/* squarified treemap 布局：纯函数，不依赖窗口库与平台 API（早期 raylib 版已退役），可单测。 */
#ifndef TREEMAP_H
#define TREEMAP_H

#include <stdint.h>

typedef struct { int x, y, w, h; } TMRect;
typedef struct { void *id; uint64_t size; TMRect rect; } TMItem;

/* 就地布局 n 个 item（size>0；0 视为 1 保底可见）。
 * 返回 0 成功。规则：面积和 == 父矩形面积（整数精确铺满）。
 * 长宽比：squarified 贪心分行只在"温和分布"下接近正方形，**不保证** max(w/h,h/w) < 2.01
 *（几何长尾分布下实测可超 2，单测 --bad 专门拿这类反例把判据逼红）；
 * 所以验收判据是"面积误差 ≤5%"，不是长宽比。
 * out 顺序=输入顺序（rect 字段写回）。 */
int tm_squarify(TMItem *items, int n, TMRect parent);

/* 长宽比辅助（单测用） */
double tm_aspect(const TMRect *r);

#endif
