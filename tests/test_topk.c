/* T2.5 单测：定长 K 二叉小顶堆（Top-K）的边界与契约。退出码 0=全过。
 * 判据：tk_push_ex 三种返回（0 拒 / 1 入 / 2 替换）按契约出现；满堆时"严格大于才换"，
 *       同 size 一律拒；evicted 交还被挤出的旧项（path 指针原样交还，由调用方释放）；
 *       tk_sorted 按 size 降序、同 size 按 path 升序，且不改动堆本身（可反复取）。
 * --bad：往正确结果里注入错项，比对判据必须抓红（反向验证用）。 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "topk.h"

static int fails = 0;
static void expect(const char *name, int ok, const char *detail)
{
    if (!ok) { fails++; printf("TK_FAIL %s :: %s\n", name, detail); }
    else printf("TK_PASS %s\n", name);
}

/* 与 tk_sorted 同一把尺子：size 降序，同 size 按 path 升序 */
static int tie_cmp(uint64_t a, const char *pa, uint64_t b, const char *pb)
{
    if (a != b) return a > b ? -1 : 1;
    return strcmp(pa, pb);
}

/* 测试里的路径全部堆分配（堆要接管指针，字面量没法 free） */
static char *dup_lit(const char *s)
{
    char *p = (char *)malloc(strlen(s) + 1);
    if (!p) { printf("OOM\n"); exit(2); }
    strcpy(p, s);
    return p;
}

static char *dup_num(const char *fmt, unsigned v)
{
    char tmp[32];
    snprintf(tmp, sizeof(tmp), fmt, v);
    return dup_lit(tmp);
}

static int same_set(const TKItem *a, int na, const TKItem *b, int nb)
{
    if (na != nb) return 0;
    for (int i = 0; i < na; i++) {
        if (a[i].size != b[i].size) return 0;
        if (strcmp(a[i].path, b[i].path) != 0) return 0;
    }
    return 1;
}

static int sorted_ok(const TKItem *o, int n)
{
    for (int i = 0; i + 1 < n; i++)
        if (tie_cmp(o[i].size, o[i].path, o[i + 1].size, o[i + 1].path) > 0) return 0;
    return 1;
}

static int heap_ok(const TopK *t)
{
    for (int i = 1; i < t->n; i++) {
        int p = (i - 1) / 2;
        if (t->buf[p].size > t->buf[i].size) return 0;
    }
    return 1;
}

/* 确定性流：N 个伪随机 size 全部灌进 K=8 的堆，同时用 O(n·K) 插入维护一份参照答案。
 * 替换语义照堆的契约镜像：只有"严格大于当前最小"才换（同 size 拒收）。
 * buf 必须由调用方持有（堆只存指针，函数返回后还要继续排序取数）。 */
static void stream_case(TopK *t, TKItem *buf, TKItem *out, int *out_n)
{
    enum { K = 8, N = 512 };
    tk_init(t, buf, K);
    TKItem ref[K];
    int rn = 0;
    uint64_t s = 0x9E3779B97F4A7C15ULL;
    for (int i = 0; i < N; i++) {
        s = s * 6364136223846793005ULL + 1442695040888963407ULL;
        uint64_t sz = (s >> 33) % 100000;
        char *path = dup_num("f_%03u.bin", (unsigned)i);
        TKItem ev;
        memset(&ev, 0, sizeof(ev));
        int r = tk_push_ex(t, sz, path, &ev);
        if (r == 2) free((char *)ev.path);  /* 被挤出的旧项交还调用方：测试负责释放 */
        else if (r == 0) free(path);    /* 被拒：所有权没转移 */
        /* 参照组（语义与堆逐条镜像） */
        if (rn < K) {
            int j = rn++;
            while (j > 0 && tie_cmp(sz, path, ref[j - 1].size, ref[j - 1].path) < 0) {
                ref[j] = ref[j - 1]; j--;
            }
            ref[j].size = sz; ref[j].path = path;
        } else if (sz > ref[rn - 1].size) {
            ref[rn - 1].size = sz; ref[rn - 1].path = path;
            for (int j = rn - 1; j > 0 && tie_cmp(ref[j].size, ref[j].path,
                                                  ref[j - 1].size, ref[j - 1].path) < 0; j--) {
                TKItem tmp = ref[j]; ref[j] = ref[j - 1]; ref[j - 1] = tmp;
            }
        }
    }
    *out_n = tk_sorted(t, out, K);
    expect("stream_count", *out_n == K, "流式灌完后堆里应是 K 个");
    expect("stream_matches_reference", same_set(out, *out_n, ref, rn), "堆结果与 O(n·K) 参照不一致");
    expect("stream_sorted_order", sorted_ok(out, *out_n), "流结果不满足降序+同 size 路径升序");
    expect("stream_heap_shape", heap_ok(t), "堆形状被破坏（父节点大于孩子）");
}

int main(int argc, char **argv)
{
    int bad = argc > 1 && strcmp(argv[1], "--bad") == 0;
    TKItem ev;

    if (bad) {
        /* 反向验证：拿到正确答案后注入错项，比对判据必须抓红——抓不到就是判据失灵 */
        TopK t;
        TKItem buf[8], out[8], out2[8];
        int n = 0;
        stream_case(&t, buf, out, &n);
        tk_sorted(&t, out2, 8);
        TKItem tam = out2[1]; out2[1] = out2[2]; out2[2] = tam;   /* 注 1：打乱顺序 */
        expect("bad_caught_order", !same_set(out, n, out2, n), "打乱顺序判据没红 = 判据失灵");
        tk_sorted(&t, out2, 8);
        out2[0].size += 1;                                          /* 注 2：错 size + 错路径 */
        expect("bad_caught_size", !same_set(out, n, out2, n), "注入错项判据没红 = 判据失灵");
        printf("TK_SUMMARY bad_mode fails=%d\n", fails);
        return fails ? 1 : 0;   /* bad 模式全 PASS 才对 */
    }

    /* K=0：buf=NULL、cap=0，一切都拒 */
    TopK z;
    tk_init(&z, NULL, 0);
    expect("k0_push_rejected", tk_push_ex(&z, 5, "x", &ev) == 0, "K=0 应一律拒收");
    TKItem so1[1];
    expect("k0_sorted_empty", tk_sorted(&z, so1, 1) == 0, "K=0 排序应返回 0 个");

    /* 基本契约：装满 → 拒小 → 换大 */
    TopK t3;
    TKItem b3[3];
    tk_init(&t3, b3, 3);
    char *p1 = dup_lit("a_100.bin"), *p2 = dup_lit("b_200.bin"), *p3 = dup_lit("c_150.bin");
    expect("fill_first", tk_push_ex(&t3, 100, p1, &ev) == 1, "未满时应收入(1)");
    expect("fill_second", tk_push_ex(&t3, 200, p2, &ev) == 1, "未满时应收入(1)");
    expect("fill_third", tk_push_ex(&t3, 150, p3, &ev) == 1, "未满时应收入(1)");
    char *p_small = dup_lit("s_050.bin");
    expect("smaller_rejected", tk_push_ex(&t3, 50, p_small, &ev) == 0, "满堆遇更小应拒收(0)");
    free(p_small);
    TKItem so3[3];
    int n3 = tk_sorted(&t3, so3, 3);
    expect("heap_intact_after_reject", n3 == 3 && so3[2].size == 100, "拒收后堆内容不该变");
    char *p_big = dup_lit("b_300.bin");
    int r = tk_push_ex(&t3, 300, p_big, &ev);
    expect("larger_replaces", r == 2 && ev.size == 100, "满堆遇更大应替换(2)并交出旧堆顶");
    expect("evicted_pointer_identity", r == 2 && ev.path == p1, "evicted 应原样交还被挤出的 path 指针");
    free(p1);   /* 所有权交还调用方：这里兑现 */
    char *p_tie = dup_lit("d_150.bin");
    expect("equal_size_rejected", tk_push_ex(&t3, 150, p_tie, &ev) == 0, "满堆遇同 size 应拒收（严格大于才换）");
    free(p_tie);

    /* K > n：cap=8 只来 4 个，全收；outcap 钳到 n */
    TopK t8;
    TKItem b8[8];
    tk_init(&t8, b8, 8);
    int all_in = 1;
    for (int i = 0; i < 4; i++)
        if (tk_push_ex(&t8, (uint64_t)(i + 1), dup_num("k_%02u.bin", (unsigned)(10 + i)), &ev) != 1) all_in = 0;
    expect("k_over_n_accepted", all_in, "未满应全收");
    TKItem so8[8];
    expect("sorted_returns_n", tk_sorted(&t8, so8, 8) == 4, "outcap 大于 n 应返回 n");
    TKItem so2[2];
    /* 契约陷阱（outcap < 堆内元素数）：返回的是【堆数组前缀】排序后的结果，
     * 不是"最大的 outcap 个"。本例堆内是 1/2/3/4 且按序插入，故前缀 = {1,2}，
     * 降序得 2,1；而真正的 top-2 应是 4,3。outcap=1 时更极端：恰好返回最小项。
     * src/topk.h 已写明 outcap 必须 >= t->n，此处把真实行为钉住，别让下个调用方误读。 */
    int n_two = tk_sorted(&t8, so2, 2);
    expect("sorted_outcap_is_heap_prefix",
           n_two == 2 && so2[0].size == 2 && so2[1].size == 1,
           "outcap<n 应返回堆数组前缀（最小两个 2,1），而非 top-2（4,3）");

    /* 同 size 排序：路径升序，钉死顺序 */
    TopK tT;
    TKItem bT[4];
    tk_init(&tT, bT, 4);
    expect("tie_push_b", tk_push_ex(&tT, 5, "p_b", &ev) == 1, "");
    expect("tie_push_a", tk_push_ex(&tT, 5, "p_a", &ev) == 1, "");
    expect("tie_push_d", tk_push_ex(&tT, 5, "p_d", &ev) == 1, "");
    expect("tie_push_c", tk_push_ex(&tT, 7, "p_c", &ev) == 1, "");
    TKItem soT[4];
    int nT = tk_sorted(&tT, soT, 4);
    int tie_ok = nT == 4
        && soT[0].size == 7 && strcmp(soT[0].path, "p_c") == 0
        && soT[1].size == 5 && strcmp(soT[1].path, "p_a") == 0
        && soT[2].size == 5 && strcmp(soT[2].path, "p_b") == 0
        && soT[3].size == 5 && strcmp(soT[3].path, "p_d") == 0;
    expect("tie_path_ascending", tie_ok, "同 size 未按 path 升序");

    /* 排序不改堆：字节级比对排序前后的堆数组 */
    TKItem snap[4];
    memcpy(snap, tT.buf, sizeof(TKItem) * 4);
    TKItem soT2[4];
    tk_sorted(&tT, soT2, 4);
    expect("sort_leaves_heap", memcmp(snap, tT.buf, sizeof(TKItem) * 4) == 0, "tk_sorted 改动了堆本身");
    expect("sorted_nondestructive", same_set(soT2, 4, soT, 4), "两次排序结果应一致");

    /* 确定性流 512 个 → K=8，与参照答案对账 */
    TopK ts;
    TKItem sbuf[8], sout[8], sout2[8];
    int sn = 0;
    stream_case(&ts, sbuf, sout, &sn);
    tk_sorted(&ts, sout2, 8);
    expect("second_sorted_same", same_set(sout2, sn, sout, sn), "第二次排序结果应一致");

    printf("TK_SUMMARY fails=%d\n", fails);
    return fails ? 1 : 0;
}
