#include "topk.h"
#include <stddef.h>
#include <string.h>

static void swap(TKItem *a, TKItem *b) { TKItem t = *a; *a = *b; *b = t; }

static void sift_down(TopK *t, int i)
{
    for (;;) {
        int l = 2 * i + 1, r = 2 * i + 2, m = i;
        if (l < t->n && t->buf[l].size < t->buf[m].size) m = l;
        if (r < t->n && t->buf[r].size < t->buf[m].size) m = r;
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
    if (t->n < t->cap) {
        t->buf[t->n].size = size; t->buf[t->n].path = path;
        t->n++;
        int i = t->n - 1;
        while (i > 0) {
            int p = (i - 1) / 2;
            if (t->buf[i].size < t->buf[p].size) { swap(&t->buf[i], &t->buf[p]); i = p; }
            else break;
        }
        return 1;
    }
    if (size > t->buf[0].size) {
        if (evicted) *evicted = t->buf[0];
        t->buf[0].size = size; t->buf[0].path = path;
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
    for (int i = cnt - 1; i > 0; i--) { /* 小顶堆逐次弹出最小放尾部 → 数组即降序 */
        swap(&cp.buf[0], &cp.buf[i]);
        cp.n = i;
        sift_down(&cp, 0);
    }
    /* 同 size 按 path 升序：稳定插入排序（≤K 个；选择主体是堆） */
    for (int i = 1; i < cnt; i++) {
        TKItem key = out[i];
        int j = i - 1;
        while (j >= 0 && out[j].size == key.size && strcmp(out[j].path, key.path) > 0) { out[j + 1] = out[j]; j--; }
        out[j + 1] = key;
    }
    return cnt;
}
