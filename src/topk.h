/* 定长 K 二叉小顶堆：全遍历维护"最大 K 个"（堆顶=这 K 个里最差的那个）。自建结构。
 * 优劣口径（堆与 tk_sorted 共用）：size 大者优；size 相同则 path 字典序小者优。
 * 于是同 size 超过 K 个时，留下的也是字典序最小的 K 个——与到达顺序无关、可复现。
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
/* 返回 0=被拒(evicted 不写) 1=直接入堆 2=替换堆顶(evicted=被挤出的旧项)
 * 满堆时仅当新项"更好"才替换：size 更大，或 size 相同且 path 更小。 */
int tk_push_ex(TopK *t, uint64_t size, const char *path, TKItem *evicted);
/* 把堆内元素按 size 降序（同 size 按 path 字典序升序）拷到 out，返回数量；不改堆。
 * 契约：outcap 必须 >= t->n。outcap < t->n 时并不会"取最大的 outcap 个"，而是只把堆
 * 数组前 outcap 个拷出来排序——小顶堆的 buf[0] 恰是这 K 个里最小的那个，于是 outcap=1
 * 返回的是最小项（与"top-1"正好相反）。会截断的调用方拿到的不是 Top-K，别当 Top-K 用。 */
int tk_sorted(TopK *t, TKItem *out, int outcap);

#endif
