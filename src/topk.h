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
/* 把堆内元素按 size 降序（同 size 按 path 字典序升序）拷到 out，返回数量；不改堆 */
int tk_sorted(TopK *t, TKItem *out, int outcap);

#endif
