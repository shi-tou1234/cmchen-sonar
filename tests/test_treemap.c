/* T2 单测：squarified 布局的数学性质。退出码 0=全过。
 * 判据（任务书）：子矩形面积和=父面积（±1px²）；长宽比 max(w/h,h/w)<2。
 * 加强：网格覆盖法逐像素验证"铺满且不重叠"（面积和相等只能证明总量对，
 *       覆盖法才能证明没有重叠+留洞的互相抵消）。
 * --bad：注入一个畸形矩形，断言必须变红（反向验证用）。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "treemap.h"

static int fails = 0;
static void expect(const char *name, int ok, const char *detail)
{
    if (!ok) { fails++; printf("TT_FAIL %s :: %s\n", name, detail); }
    else printf("TT_PASS %s\n", name);
}

static double max_aspect_in(const TMItem *it, int n)
{
    double worst = 0;
    for (int i = 0; i < n; i++) {
        const TMRect *r = &it[i].rect;
        if (r->w <= 0 || r->h <= 0) continue;
        double a = tm_aspect(r);
        if (a > worst) worst = a;
    }
    return worst;
}

/* 网格覆盖：每像素恰好被一个 rect 覆盖 */
static int exact_cover(const TMItem *it, int n, TMRect p)
{
    unsigned char *g = (unsigned char *)calloc((size_t)p.w * p.h, 1);
    if (!g) return 0;
    int ok = 1;
    for (int i = 0; i < n && ok; i++) {
        const TMRect *r = &it[i].rect;
        if (r->x < p.x || r->y < p.y || r->x + r->w > p.x + p.w || r->y + r->h > p.y + p.h) { ok = 0; break; }
        for (int y = 0; y < r->h; y++)
            for (int x = 0; x < r->w; x++)
                if (++g[(size_t)(r->y - p.y + y) * p.w + (r->x - p.x + x)] != 1) { ok = 0; break; }
    }
    if (ok) {
        size_t tot = (size_t)p.w * p.h;
        for (size_t i = 0; i < tot; i++) if (g[i] != 1) { ok = 0; break; }
    }
    free(g);
    return ok;
}

static void run_case(const char *name, const uint64_t *sizes, int n, TMRect p)
{
    TMItem *it = (TMItem *)calloc((size_t)n, sizeof(TMItem));
    if (!it) { printf("OOM\n"); exit(2); }
    for (int i = 0; i < n; i++) { it[i].size = sizes[i]; it[i].id = (void *)(intptr_t)i; }
    int rc = tm_squarify(it, n, p);
    expect("rc", rc == 0, "return code");
    uint64_t sum = 0;
    for (int i = 0; i < n; i++) sum += (uint64_t)it[i].rect.w * (uint64_t)it[i].rect.h;
    uint64_t area = (uint64_t)p.w * (uint64_t)p.h;
    uint64_t diff = sum > area ? sum - area : area - sum;
    char det[128];
    sprintf(det, "sum=%llu area=%llu", (unsigned long long)sum, (unsigned long long)area);
    expect(name, diff <= 1, det);
    double wa = max_aspect_in(it, n);
    sprintf(det, "worst_aspect=%.3f", wa);
    expect("aspect", wa < 2.0, det);
    expect("cover", exact_cover(it, n, p), "像素覆盖不恰好");
    free(it);
}

int main(int argc, char **argv)
{
    int bad = argc > 1 && strcmp(argv[1], "--bad") == 0;
    TMRect pa = { 0, 0, 100, 60 };
    uint64_t a[] = { 6, 6, 4, 3, 3, 2 };
    run_case("caseA_area", a, 6, pa);

    TMRect pb = { 5, 7, 150, 90 };
    uint64_t b[] = { 9, 9, 6, 6, 4, 4, 3, 3 };
    run_case("caseB_area", b, 8, pb);

    /* 手算精确小例：两个等大 cell 铺 2×1 → 两个 1×1 */
    TMRect pc = { 0, 0, 2, 1 };
    TMItem ic[2] = { { 0, 1, {0,0,0,0} }, { 0, 1, {0,0,0,0} } };
    ic[0].id = (void *)0; ic[1].id = (void *)1;
    tm_squarify(ic, 2, pc);
    uint64_t s2 = (uint64_t)ic[0].rect.w * ic[0].rect.h + (uint64_t)ic[1].rect.w * ic[1].rect.h;
    expect("tiny_exact", s2 == 2 && exact_cover(ic, 2, pc), "2x1 未精确分两格");

    if (bad) {
        /* 反向验证素材 1：几何长尾序列——squarified 对它不收敛于 <2，判据必须抓到红 */
        TMRect pg = { 0, 0, 320, 240 };
        uint64_t g[] = { 512, 256, 128, 64, 32, 16, 8, 4, 2, 1 };
        TMItem *it = (TMItem *)calloc(10, sizeof(TMItem));
        for (int k = 0; k < 10; k++) { it[k].size = g[k]; it[k].id = (void *)(intptr_t)k; }
        tm_squarify(it, 10, pg);
        expect("geom_tail_cover", exact_cover(it, 10, pg), "长尾也应铺满");
        expect("geom_tail_red", max_aspect_in(it, 10) >= 2.0, "判据竟没抓红=判据失灵");
        free(it);
        /* 素材 2：人为注入畸形 → 断言必红 */
        TMItem inj[1] = { { 0, 100, {0, 0, 10, 1} } };
        inj[0].id = (void *)0;
        double w = tm_aspect(&inj[0].rect);
        expect("inject_bad_would_fail", w >= 2.0, "注入的畸形没让判据红 = 判据失灵");
        printf("TT_SUMMARY bad_mode fails=%d\n", fails);
        return fails ? 1 : 0; /* bad 模式全 PASS 才对 */
    }
    printf("TT_SUMMARY fails=%d\n", fails);
    return fails ? 1 : 0;
}
