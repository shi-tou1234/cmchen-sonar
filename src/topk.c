#include "topk.h"
#include <stddef.h>
#include <string.h>

static void swap(TKItem *a, TKItem *b) { TKItem t = *a; *a = *b; *b = t; }

/* "a 比 b 更差"——Top-K 收的是最大的 K 个，堆顶是这 K 个里最差的那个。
 * 主序：size 大者优先；并列：path 字典序小者优先。次级键必须和到达顺序无关，
 * 否则同大小的文件超过 K 个时，谁上榜取决于目录枚举顺序（同一份数据两次跑
 * 可能给出两张不同的榜）。堆与 tk_sorted 用的是同一把尺子。 */
static int tk_worse(const TKItem *a, const TKItem *b)
{
    if (a->size != b->size) return a->size < b->size;
    return strcmp(a->path, b->path) > 0;
}

static void sift_down(TopK *t, int i)
{
    for (;;) {
        int l = 2 * i + 1, r = 2 * i + 2, m = i;
        if (l < t->n && tk_worse(&t->buf[l], &t->buf[m])) m = l;
        if (r < t->n && tk_worse(&t->buf[r], &t->buf[m])) m = r;
        if (m == i) return;
        swap(&t->buf[i], &t->buf[m]);
        i = m;
    }
}

void tk_init(TopK *t, TKItem *buf, int cap)
{
    t->buf = buf; t->cap = cap; t->n = 0;
}

int tk_push_ex(TopK *t, uint64_t size, const char *path, TKItem *evicted)
{
    if (t->cap <= 0) return 0;
    TKItem item; item.size = size; item.path = path;
    if (t->n < t->cap) {
        t->buf[t->n] = item;
        t->n++;
        int i = t->n - 1;
        while (i > 0) {
            int p = (i - 1) / 2;
            if (tk_worse(&t->buf[i], &t->buf[p])) { swap(&t->buf[i], &t->buf[p]); i = p; }
            else break;
        }
        return 1;
    }
    /* 满堆：只有比"当前最差项"更好才换。同 size 时比 path——路径更小的挤掉路径更大的，
     * 于是最终留下的永远是同 size 里字典序最小的那 K 个，与到达顺序无关。 */
    if (tk_worse(&t->buf[0], &item)) {
        if (evicted) *evicted = t->buf[0];
        t->buf[0] = item;
        sift_down(t, 0);
        return 2;
    }
    return 0;
}

int tk_sorted(TopK *t, TKItem *out, int outcap)
{
    int cnt = t->n < outcap ? t->n : outcap;
    for (int i = 0; i < cnt; i++) out[i] = t->buf[i];
    TopK cp; cp.buf = out; cp.cap = cnt; cp.n = cnt;
    for (int i = cnt / 2 - 1; i >= 0; i--) sift_down(&cp, i);
    for (int i = cnt - 1; i > 0; i--) { /* 小顶堆逐次弹出最差项放尾部 → 数组即 优→差 */
        swap(&cp.buf[0], &cp.buf[i]);
        cp.n = i;
        sift_down(&cp, 0);
    }
    /* 同 size 按 path 升序：堆已经用同一把尺子排过，这一趟是廉价的最终守卫
     * （≤K 个；若以后有人改动堆的比较器而忘了这里，它仍能把顺序扳回来）。 */
    for (int i = 1; i < cnt; i++) {
        TKItem key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].size == key.size && strcmp(out[j].path, key.path) > 0) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return cnt;
}
