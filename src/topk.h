/* 定长 K 二叉小顶堆：全遍历维护"最大 K 个"（堆顶=第K大）。自建结构。
 * path 所有权约定：插入/替换成功后归堆；替换被挤出的项经 evicted 交还调用方释放。 */
#ifndef TOPK_H
#define TOPK_H

#include <stdint.h>

typedef struct { uint64_t size; const char *path; } TKItem;

typedef struct {
    TKItem *buf;
    int cap, n;
} TopK;

void tk_init(TopK *t, TKItem *buf, int cap);
/* 返回 0=被拒(evicted 不写) 1=直接入堆 2=替换堆顶(evicted=被挤出的旧项) */
int tk_push_ex(TopK *t, uint64_t size, const char *path, TKItem *evicted);
/* 把堆内元素按 size 降序（同 size 按 path 字典序升序）拷到 out，返回数量；不改堆。
 * 契约：outcap 必须 >= t->n。outcap < t->n 时并不会"取最大的 outcap 个"，而是只把堆
 * 数组前 outcap 个拷出来排序——小顶堆的 buf[0] 恰是这 K 个里最小的那个，于是 outcap=1
 * 返回的是最小项（与"top-1"正好相反）。会截断的调用方拿到的不是 Top-K，别当 Top-K 用。 */
int tk_sorted(TopK *t, TKItem *out, int outcap);

#endif
