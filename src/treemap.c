/* squarified treemap（Bruls 经典）：
 * 权重先归一为父矩形的"像素面积"（double），分行判定/行厚/格宽全在像素面积域，
 * 最后整数化：每行末格吃掉剩余边长、末行吃掉剩余厚度 → 整数精确铺满（cover 单测保证）。 */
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
    double area;   /* 归一后的像素面积 */
    uint64_t orig; /* 原始权重（同面积时稳定排序键） */
    int idx;
    TMRect rect;
} Cell;

static int cmp_desc(const void *a, const void *b)
{
    const Cell *x = (const Cell *)a, *y = (const Cell *)b;
    if (x->area != y->area) return (x->area < y->area) ? 1 : -1;
    if (x->orig != y->orig) return (x->orig < y->orig) ? 1 : -1;
    return x->idx - y->idx;
}

/* 行 [row, row+rn) 在边长 side 下的最差长宽比（像素面积域，经典公式） */
static double worst_ratio(const Cell *row, int rn, double rowA, double side)
{
    double worst = 0.0;
    if (rowA <= 0 || side <= 0) return 1.0;
    double s2 = side * side;
    double ra2 = rowA * rowA;
    for (int i = 0; i < rn; i++) {
        double si = row[i].area;
        if (si <= 0) continue;
        double v1 = s2 * si / ra2;
        double v2 = ra2 / (s2 * si);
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
        cs[i].orig = items[i].size ? items[i].size : 1;
        cs[i].idx = i;
        total += cs[i].orig;
    }
    double S = (double)parent.w * (double)parent.h;
    for (int i = 0; i < n; i++) cs[i].area = (double)cs[i].orig / (double)total * S;
    qsort(cs, (size_t)n, sizeof(Cell), cmp_desc);

    int rx = parent.x, ry = parent.y, rw = parent.w, rh = parent.h;
    int i = 0;
    while (i < n) {
        if (rw <= 0 || rh <= 0) { /* 不应发生；兜底零格 */
            for (; i < n; i++) { cs[i].rect = (TMRect){ parent.x + parent.w - 1, parent.y + parent.h - 1, 0, 0 }; }
            break;
        }
        /* 经典方向规则：沿短边铺条——w>=h 时铺左侧竖列(side=高)，否则铺顶横条(side=宽) */
        int horiz = rw < rh;
        double side = horiz ? (double)rw : (double)rh;
        int rn = 1;
        double rowA = cs[i].area;
        while (i + rn < n) {
            double tryA = rowA + cs[i + rn].area;
            /* 经典条件：加入下一个不会让最差比变差才加入 */
            if (worst_ratio(&cs[i], rn, rowA, side) >= worst_ratio(&cs[i], rn + 1, tryA, side)) {
                rowA = tryA; rn++;
            } else break;
        }
        /* 行厚 t：非末行 = ceil(rowA/side)（夹到剩余），末行吸收全部剩余 */
        int t;
        int is_last = (i + rn >= n);
        if (is_last) t = horiz ? rh : rw;
        else {
            t = (int)((rowA + side - 1.0) / side);
            if (t < 1) t = 1;
            if (horiz) { if (t > rh) t = rh; } else { if (t > rw) t = rw; }
        }
        int span = horiz ? rw : rh;
        int pos = horiz ? rx : ry;
        int used = 0;
        for (int j = 0; j < rn; j++) {
            int cl;
            if (j == rn - 1) cl = span - used; /* 末格吃剩余 → 精确 */
            else {
                cl = (int)(cs[i + j].area / (double)t);
                int reserve = rn - 1 - j;
                if (cl > span - used - reserve) cl = span - used - reserve;
                if (cl < 0) cl = 0;
            }
            if (horiz) cs[i + j].rect = (TMRect){ pos, ry, cl, t };
            else       cs[i + j].rect = (TMRect){ rx, pos, t, cl };
            pos += cl; used += cl;
        }
        if (horiz) { ry += t; rh -= t; } else { rx += t; rw -= t; }
        i += rn;
    }
    for (int k = 0; k < n; k++) items[cs[k].idx].rect = cs[k].rect;
    free(cs);
    return 0;
}
