/* 重复文件查找：大小分桶 → xxh64 头尾 4KB 抽样 → 同桶全量 xxh64；
 * 桶中剩 1 立即终止；硬链接(同卷号+文件索引)去重；0 字节文件忽略。 */
#ifndef DEDUP_H
#define DEDUP_H

#include "scan.h"

typedef struct { uint64_t size; int *members; int n; } DupGroup;

/* 运行扫描；返回组数（malloc 数组，dup_free 释放）。out 可为 NULL 只计数。 */
int dup_run(const Scanner *s, DupGroup **out);
void dup_free(DupGroup *groups, int n);
/* 导出 JSON 报告（组按 size 降序、同 size 首路径升序；成员路径升序） */
int dup_report_json(const Scanner *s, const DupGroup *groups, int n, const char *path_utf8);

#endif
