/* squarified treemap：
 * 1) 整数权重按原大小（0 保底 1）；
 * 2) 经典分行（worst-ratio 判定），行厚 t=ceil(行面积/边长)，最后一行吸收剩余厚/宽；
 * 3) 输出矩形精确铺满父矩形（不重叠、和=父面积由铺满构造保证）。 */
#include "treemap.h"
#include <stdlib.h>
#include <string.h>

double tm_aspect(const TMRect *r)
{
    if (r->w <= 0 || r->h <= 0) return 1.0;
    double a = (double)r->w / (double)r->h;
    return a > 1.0 ? a : 1.0 / a;
}

typedef struct {
    uint64_t w;   /* 权重（≥1） */
    int idx;      /* 原输入索引 */
    TMRect rect;
} Cell;

static int cmp_desc(const void *a, const void *b)
{
    const Cell *x = (const Cell *)a, *y = (const Cell *)b;
    if (x->w != y->w) return (x->w < y->w) ? 1 : -1;
    return x->idx - y->idx;
}

/* 行 [row, row+rn) 的最差长宽比；行厚近似 rowA/side */
static double worst_ratio(const Cell *row, int rn, uint64_t rowA, double side)
{
    double worst = 0.0;
    if (rowA == 0 || side <= 0) return 1.0;
    double s2 = side * side;
    double ra = (double)rowA * (double)rowA;
    for (int i = 0; i < rn; i++) {
        double si = (double)row[i].w;
        if (si <= 0) continue;
        double v1 = s2 * si / ra;
        double v2 = ra / (s2 * si);
        double v = v1 > v2 ? v1 : v2;
        if (v > worst) worst = v;
    }
    return worst;
}

int tm_squarify(TMItem *items, int n, TMRect parent)
{
    if (n < 0 || parent.w <= 0 || parent.h <= 0) return -1;
    if (n == 0) return 0;
    Cell *cs = (Cell *)calloc((size_t)n, sizeof(Cell));
    if (!cs) return -1;
    uint64_t total = 0;
    for (int i = 0; i < n; i++) {
        cs[i].w = items[i].size ? items[i].size : 1;
        cs[i].idx = i;
        total += cs[i].w;
    }
    /* 布局在 double 面积域计算，整数取整铺满 */
    qsort(cs, (size_t)n, sizeof(Cell), cmp_desc);

    int rx = parent.x, ry = parent.y, rw = parent.w, rh = parent.h;
    uint64_t remW = total;
    int i = 0;
    while (i < n) {
        if (rw <= 0 || rh <= 0) {
            for (; i < n; i++) { cs[i].rect.x = parent.x + parent.w - 1; cs[i].rect.y = parent.y + parent.h - 1; cs[i].rect.w = 0; cs[i].rect.h = 0; }
            break;
        }
        int horiz = rw >= rh;
        double side = horiz ? (double)rw : (double)rh;
        int rn = 1;
        uint64_t rowA = cs[i].w;
        while (i + rn < n) {
            uint64_t tryA = rowA + cs[i + rn].w;
            /* 最后一行强制吸收剩余：若剩余项占剩余权重 >80%，直接全收 */
            int last_run = (tryA * 5 >= remW * 4);
            if (last_run || worst_ratio(&cs[i], rn, rowA, side) >= worst_ratio(&cs[i], rn + 1, tryA, side)) {
                rowA = tryA; rn++;
                if (last_run) break;
            } else break;
        }
        int t;
        if (i + rn >= n) t = horiz ? rh : rw; /* 末行吸收剩余厚/宽 → 精确铺满 */
        else {
            /* 行厚 = 行像素面积/边长；行像素面积 = rowA/remW * 剩余面积 */
            t = (int)(((double)rowA * (double)rw * (double)rh) / (double)remW / side + 0.999999);
            if (t < 1) t = 1;
            if (horiz) { if (t > rh) t = rh; } else { if (t > rw) t = rw; }
        }
        int pos = horiz ? rx : ry;
        int used = 0;
        int span = horiz ? rw : rh;
        for (int j = 0; j < rn; j++) {
            int cl;
            if (j == rn - 1) cl = span - used;
            else {
                double cellArea = ((double)cs[i + j].w * (double)rw * (double)rh) / (double)remW;
                cl = (int)(cellArea / (double)t);
                int reserve = rn - 1 - j;
                if (cl > span - used - reserve) cl = span - used - reserve;
                if (cl < 0) cl = 0;
            }
            if (horiz) { cs[i + j].rect.x = pos; cs[i + j].rect.y = ry; cs[i + j].rect.w = cl; cs[i + j].rect.h = t; }
            else       { cs[i + j].rect.x = rx; cs[i + j].rect.y = pos; cs[i + j].rect.w = t; cs[i + j].rect.h = cl; }
            pos += cl; used += cl;
        }
        if (horiz) { ry += t; rh -= t; } else { rx += t; rw -= t; }
        remW -= rowA;
        i += rn;
    }
    for (int k = 0; k < n; k++) items[cs[k].idx].rect = cs[k].rect;
    free(cs);
    return 0;
}
