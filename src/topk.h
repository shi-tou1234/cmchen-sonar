/* 定长 K 二叉小顶堆：全遍历维护"最大 K 个"（堆顶=第K大，被踢的最小者）。
 * 自建结构，不许 qsort 冒名。 */
#ifndef TOPK_H
#define TOPK_H

#include <stdint.h>

typedef struct { uint64_t size; const char *path; } TKItem;

typedef struct {
    TKItem *buf;   /* 容量 cap 的小顶堆（按 size） */
    int cap, n;
} TopK;

void tk_init(TopK *t, TKItem *buf, int cap);
/* 塞入一个；若堆满且比堆顶大则替换堆顶并下沉。返回 1=进了堆 0=被丢弃 */
int tk_push(TopK *t, uint64_t size, const char *path);
/* 把堆内元素按 size 降序输出（堆排，不额外分配）；返回数量 */
int tk_sorted(TopK *t, TKItem *out, int outcap);
/* 当前第K大（堆顶）大小；不满时返回 0（全收） */
uint64_t tk_min_in_heap(const TopK *t);

#endif
