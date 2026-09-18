#include "topk.h"
#include <stddef.h>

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

int tk_push(TopK *t, uint64_t size, const char *path)
{
    if (t->n < t->cap) {
        t->buf[t->n].size = size; t->buf[t->n].path = path;
        t->n++;
        /* 上浮 */
        int i = t->n - 1;
        while (i > 0) {
            int p = (i - 1) / 2;
            if (t->buf[i].size < t->buf[p].size) { swap(&t->buf[i], &t->buf[p]); i = p; }
            else break;
        }
        return 1;
    }
    if (t->cap == 0) return 0;
    if (size > t->buf[0].size) {           /* 比第K大：踢堆顶 */
        t->buf[0].size = size; t->buf[0].path = path;
        sift_down(t, 0);
        return 1;
    }
    return 0;
}

uint64_t tk_min_in_heap(const TopK *t)
{
    return (t->n >= t->cap) ? t->buf[0].size : 0;
}

int tk_sorted(TopK *t, TKItem *out, int outcap)
{
    int cnt = t->n < outcap ? t->n : outcap;
    for (int i = 0; i < cnt; i++) out[i] = t->buf[i];
    TopK cp; cp.buf = out; cp.cap = cnt; cp.n = cnt;
    for (int i = cnt / 2 - 1; i >= 0; i--) sift_down(&cp, i);
    for (int i = cnt - 1; i > 0; i--) {          /* 堆排：升序 */
        swap(&cp.buf[0], &cp.buf[i]);
        cp.n = i;
        sift_down(&cp, 0);
    }
    for (int i = 0; i < cnt / 2; i++) swap(&out[i], &out[cnt - 1 - i]); /* 反转→降序 */
    return cnt;
}
